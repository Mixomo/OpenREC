#include "recorder.h"

#include "ac3.h"
#include "annexb.h"
#include "audio.h"
#include "capture.h"
#include "compare.h"
#include "cursor.h"
#include "game_capture.h"
#include "hdr_convert.h"
#include "input.h"
#include "telemetry.h"
#include "overlay.h"
#include "hevc_vui.h"
#include "media_types.h"
#include "remux.h"
#include "screenshot.h"
#include "video_encoder.h"

#include <windows.h>
#include <avrt.h>
#include <d3d10_1.h>    // ID3D10Multithread (implemented by D3D11 contexts)
#include <d3d11_1.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kAudioRate = AudioSource::kRate;
constexpr size_t kMaxPool = 16;

std::wstring Hex(HRESULT hr) {
    wchar_t buf[16];
    swprintf(buf, 16, L"0x%08X", static_cast<unsigned>(hr));
    return buf;
}

uint64_t PackLuid(LUID l) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(l.HighPart)) << 32) | l.LowPart;
}

ULONG RefCount(IUnknown* u) {
    u->AddRef();
    return u->Release();
}

struct Size { UINT w, h; };

// Output canvas: the source's native height, or any requested height (lower or higher: the GPU video
// processor scales either way, no fixed steps); width from the aspect ratio (letterbox / pillarbox,
// source never stretched).
Size ComputeCanvas(UINT srcW, UINT srcH, UINT outputHeight, AspectMode aspect) {
    const double ar = AspectRatio(aspect, static_cast<double>(srcW) / srcH);
    double h = outputHeight ? outputHeight : srcH;
    double w = h * ar;   // a wider aspect adds bars around the source at its native size
    UINT wi = static_cast<UINT>(std::lround(w)) & ~1u, hi = static_cast<UINT>(std::lround(h)) & ~1u;
    return {std::max(wi, 2u), std::max(hi, 2u)};
}

RECT FitInside(UINT srcW, UINT srcH, Size canvas) {
    const double sa = static_cast<double>(srcW) / srcH;
    double dw = canvas.w, dh = dw / sa;
    if (dh > canvas.h) { dh = canvas.h; dw = dh * sa; }
    const LONG w = static_cast<LONG>(dw) & ~1L, h = static_cast<LONG>(dh) & ~1L;
    const LONG x = (((LONG)canvas.w - w) / 2) & ~1L, y = (((LONG)canvas.h - h) / 2) & ~1L;
    return RECT{x, y, x + w, y + h};
}

bool FindOutput(UINT monitorIndex, ComPtr<IDXGIAdapter1>& adapter, ComPtr<IDXGIOutput>& output) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    UINT remaining = monitorIndex;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> ad;
        if (factory->EnumAdapters1(a, &ad) == DXGI_ERROR_NOT_FOUND) return false;
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> out;
            if (ad->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            if (remaining-- == 0) { adapter = ad; output = out; return true; }
        }
    }
}

HRESULT CreateDevice(IDXGIAdapter* adapter, ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                   levels, _countof(levels), D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (SUCCEEDED(hr)) {
        ComPtr<ID3D10Multithread> mt;   // encoder threads share the device
        if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
    }
    return hr;
}

HevcColour HevcColourFor(bool hdr10) {
    HevcColour c;
    if (hdr10) { c.primaries = 9; c.transfer = 16; c.matrix = 9; }
    return c;
}

// Returns a copy of the sample with patched parameter sets, or nullptr when nothing changed. The
// encoder's own sample is never modified: hardware encoders recycle them from a private pool.
ComPtr<IMFSample> PatchSampleColour(IMFSample* sample, bool hdr10) {
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(sample->ConvertToContiguousBuffer(&buf))) return nullptr;
    BYTE* data = nullptr;
    DWORD len = 0;
    if (FAILED(buf->Lock(&data, nullptr, &len))) return nullptr;
    std::vector<uint8_t> fixed;
    const bool changed = PatchHevcColour(data, len, HevcColourFor(hdr10), fixed);
    buf->Unlock();
    if (!changed) return nullptr;
    ComPtr<IMFSample> ns;
    ComPtr<IMFMediaBuffer> nb;
    if (FAILED(MFCreateSample(&ns)) || FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(fixed.size()), &nb))) return nullptr;
    BYTE* dst = nullptr;
    nb->Lock(&dst, nullptr, nullptr);
    memcpy(dst, fixed.data(), fixed.size());
    nb->Unlock();
    nb->SetCurrentLength(static_cast<DWORD>(fixed.size()));
    ns->AddBuffer(nb.Get());
    sample->CopyAllItems(ns.Get());   // clean point and other flags
    LONGLONG t = 0;
    if (SUCCEEDED(sample->GetSampleTime(&t))) ns->SetSampleTime(t);
    if (SUCCEEDED(sample->GetSampleDuration(&t))) ns->SetSampleDuration(t);
    return ns;
}

// AV1: the sequence header OBU (type 1) of the first temporal unit.
std::vector<uint8_t> ExtractAv1SequenceHeader(const uint8_t* d, size_t n) {
    size_t i = 0;
    while (i < n) {
        const uint8_t h = d[i];
        const int type = (h >> 3) & 0xF;
        const bool ext = (h >> 2) & 1, hasSize = (h >> 1) & 1;
        size_t p = i + 1 + (ext ? 1 : 0);
        uint64_t size = 0;
        if (hasSize) {
            for (int k = 0; k < 8 && p < n; ++k) {
                const uint8_t b = d[p++];
                size |= static_cast<uint64_t>(b & 0x7F) << (7 * k);
                if (!(b & 0x80)) break;
            }
        } else {
            size = n - p;
        }
        if (p + size > n) break;
        if (type == 1) return std::vector<uint8_t>(d + i, d + p + size);
        i = p + static_cast<size_t>(size);
    }
    return {};
}


std::wstring FileStamp() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[64];
    swprintf(name, 64, L"OpenREC_%04d%02d%02d_%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return name;
}

// Safe file-name part from a device / app name.
std::wstring FilePart(const std::wstring& s) {
    std::wstring r;
    for (wchar_t c : s) {
        if (wcschr(L"\\/:*?\"<>|", c) || c < 32) r += L'_';
        else r += c;
        if (r.size() >= 40) break;
    }
    while (!r.empty() && (r.back() == L' ' || r.back() == L'.')) r.pop_back();
    return r.empty() ? L"source" : r;
}

// Refresh rate of a display (GDI name such as \\.\DISPLAY1), rounded to whole Hz from the exact
// rational rate: 59.94 Hz is 60, 143.98 Hz is 144. EnumDisplaySettings truncates (59, 143), which
// would hide 60 / 144 fps from the display's divisors and keep the display lock off at those rates.
uint32_t DisplayRefreshHz(const wchar_t* gdiName) {
    UINT32 nPaths = 0, nModes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &nPaths, &nModes) == ERROR_SUCCESS && nPaths) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(nPaths);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(nModes);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &nPaths, paths.data(), &nModes, modes.data(), nullptr) == ERROR_SUCCESS) {
            for (UINT32 i = 0; i < nPaths; ++i) {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
                src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                src.header.size = sizeof(src);
                src.header.adapterId = paths[i].sourceInfo.adapterId;
                src.header.id = paths[i].sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || _wcsicmp(src.viewGdiDeviceName, gdiName) != 0) continue;
                const auto& r = paths[i].targetInfo.refreshRate;
                if (r.Denominator && r.Numerator) return static_cast<uint32_t>(std::lround(static_cast<double>(r.Numerator) / r.Denominator));
            }
        }
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    return EnumDisplaySettingsW(gdiName, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1 ? dm.dmDisplayFrequency : 0;
}

} // namespace

const wchar_t* ToString(FeedPath p) {
    switch (p) {
        case FeedPath::ZeroCopy:     return L"zero-copy (GPU)";
        case FeedPath::CrossAdapter: return L"cross-GPU copy";
        default:                     return L"system memory";
    }
}

std::vector<DisplayInfo> ListDisplays() {
    std::vector<DisplayInfo> out;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return out;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 ad{};
        adapter->GetDesc1(&ad);
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC d{};
            output->GetDesc(&d);
            DisplayInfo info;
            info.name = d.DeviceName;
            info.rect = d.DesktopCoordinates;
            info.width = d.DesktopCoordinates.right - d.DesktopCoordinates.left;
            info.height = d.DesktopCoordinates.bottom - d.DesktopCoordinates.top;
            info.adapterLuid = PackLuid(ad.AdapterLuid);
            info.adapterName = ad.Description;
            info.adapterVendor = ad.VendorId;
            info.adapterVram = DedicatedVramBytes(ad.AdapterLuid.LowPart, ad.AdapterLuid.HighPart, ad.DedicatedVideoMemory);
            info.refreshHz = DisplayRefreshHz(d.DeviceName);
            ComPtr<IDXGIOutput6> o6;
            if (SUCCEEDED(output.As(&o6))) {
                DXGI_OUTPUT_DESC1 d1{};
                o6->GetDesc1(&d1);
                info.hdr = d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                info.maxLuminance = d1.MaxLuminance;
                info.hdrCapable = info.hdr || d1.MaxLuminance >= 400.0f;
            }
            out.push_back(info);
        }
    }
    return out;
}

uint32_t DisplayIndexForWindow(HWND hwnd) {
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return 0;
    const auto list = ListDisplays();
    for (uint32_t i = 0; i < list.size(); ++i)
        if (list[i].name == mi.szDevice) return i;
    return 0;
}

const EncoderInfo* ChooseEncoder(const Settings& s, const HwCaps& hw, uint64_t captureLuid, std::wstring& error) {
    // Encoders the driver declares but the probe could not open are skipped; when 10-bit is
    // wanted, encoders that proved they can do it come first.
    const bool wantTen = s.tenBit || s.hdr;
    std::vector<const EncoderInfo*> list, rejected;
    for (auto* e : hw.ForCodec(s.codec, true)) (e->usable ? list : rejected).push_back(e);
    if (wantTen)
        std::stable_partition(list.begin(), list.end(), [](const EncoderInfo* e) { return e->tenBit || !e->probed; });
    std::vector<const EncoderInfo*> hwList, swList;
    for (auto* e : list) (e->hardware ? hwList : swList).push_back(e);

    if (s.encoderMode == EncoderMode::Software) {
        if (!swList.empty()) return swList.front();
        error = std::wstring(trw(L"Windows no tiene codificador por software ", L"Windows has no software ")) + ShortName(s.codec) + trw(L"; usa uno por hardware", L" encoder; use a hardware encoder");
        return nullptr;
    }
    if (!s.encoderKey.empty()) {
        for (auto* e : rejected)
            if (e->Key() == s.encoderKey) {
                error = e->friendlyName + trw(L" lo declara el driver, pero no funciona en esta GPU: ", L" is declared by the driver but does not work on this GPU: ") + e->probeError;
                return nullptr;
            }
        for (auto* e : list)
            if (e->Key() == s.encoderKey && (e->hardware || s.encoderMode == EncoderMode::Auto)) return e;
    }
    for (auto* e : hwList)
        if (e->adapterLuid == captureLuid) return e;   // same GPU as the display: zero-copy
    if (!hwList.empty()) return hwList.front();
    if (s.encoderMode == EncoderMode::Auto && !swList.empty()) return swList.front();
    error = std::wstring(trw(L"No hay codificador por hardware ", L"No working hardware ")) + ShortName(s.codec) + trw(L" en este PC", L" encoder on this PC");
    if (!rejected.empty())
        error += L" (" + rejected.front()->friendlyName + L" is declared by the driver but failed: " +
                 rejected.front()->probeError + L")";
    return nullptr;
}

struct PoolSurface {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11VideoProcessorOutputView> view;   // zero-copy only
    ULONG idleRefs = 0;                            // refcount when nobody else holds it
};

// Frame rate comparison in separate files: every output but the main one (the fastest, which goes
// through the regular encoder and file) has its own encoder and file, fed from the same capture.
struct Recorder::SideOut {
    uint32_t output = 0;                   // index in Settings::compareFps
    double fps = 60;
    VideoEncoder enc;
    std::vector<PoolSurface> pool;
    ComPtr<IMFSinkWriter> writer;
    DWORD vidStream = 0;
    std::wstring file;
    std::vector<ComPtr<IMFSample>> early;  // encoded before the main file existed (its audio tracks come first)
    bool audio = false;
    bool vfrFirst = true;                  // variable frame rate: the next frame is this file's first
    ComPtr<IMFSample> held;                // variable frame rate: the last encoded frame, waiting for its duration
};

namespace {
// One audio track of the output.
struct AudioTrackOut {
    IMFSinkWriter* writer = nullptr;   // the video file or one of audioWriters (null for a raw .ac3)
    DWORD stream = 0;
    int source = -1;                   // mixer source index; -1 = the mix
    // AC-3: OpenRec encodes, the writer only muxes whole frames (or they go to a raw .ac3 file)
    std::shared_ptr<Ac3Encoder> ac3;
    std::shared_ptr<FILE> raw;
    std::wstring rawPath;
    uint64_t ac3Frames = 0;
    std::vector<uint8_t> ac3Bytes;
};
// Vertical blanks of one display, timed on a thread of its own (IDXGIOutput::WaitForVBlank).
// The capture loop takes each frame in the middle of a refresh interval instead of wherever its
// timer happens to fire: a timer close to a vblank would sometimes catch the frame before it and
// sometimes the one after, which shows as judder (uneven motion) that was not on screen.
class VBlankClock {
public:
    ~VBlankClock() { Stop(); }
    void Start(IDXGIOutput* output) {
        output_ = output;
        stop_ = false;
        thread_ = std::thread([this] { Run(); });
    }
    void Stop() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
    }
    // Last vblank and refresh period (QPC ticks). False while unknown or irregular (variable
    // refresh rate in use, display asleep): then the capture keeps its own timer.
    bool Get(double& last, double& period) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!locked_) return false;
        last = last_;
        period = period_;
        return true;
    }

private:
    void Run() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);   // wake-up delay = phase error
        LARGE_INTEGER freq;
        QueryPerformanceFrequency(&freq);
        std::vector<double> intervals;
        std::deque<std::pair<double, double>> history;   // (vblank number, filtered time), last ~2 s
        double prev = 0;
        double grid = 0;    // filtered vblank time: the thread can wake late, never early
        double count = 0;   // vblanks since the start (gaps counted by the period)
        double period = 0;
        while (!stop_) {
            if (FAILED(output_->WaitForVBlank())) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                std::lock_guard<std::mutex> lock(mutex_);
                locked_ = false;
                continue;
            }
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            const double t = static_cast<double>(now.QuadPart);
            if (prev > 0) intervals.push_back(t - prev);
            prev = t;
            if (intervals.size() > 64) intervals.erase(intervals.begin());
            double median = 0, spread = 1;
            if (intervals.size() >= 16) {
                std::vector<double> sorted = intervals;
                std::sort(sorted.begin(), sorted.end());
                median = sorted[sorted.size() / 2];
                // Middle half of the intervals: a steady refresh keeps it within a few % of the median
                // even when some wake-ups are late (a busy CPU, the encoder), while a variable refresh
                // rate (G-Sync / FreeSync following a game) spreads it far wider.
                spread = (sorted[sorted.size() * 3 / 4] - sorted[sorted.size() / 4]) / median;
            }
            if (period <= 0 || std::fabs(median - period) > 0.02 * period) period = median;   // start / mode change
            // Phase of the refresh grid: a wake-up earlier than predicted means the grid was late
            // (take it at once); a later one is mostly scheduling delay (follow it slowly).
            if (period > 0 && grid > 0) {
                const double n = std::round((t - grid) / period);
                const double predicted = grid + period * n;
                const double err = t - predicted;
                grid = err < 0 ? t : predicted + 0.02 * err;
                count += n;
                // The period as the slope over the last ~2 s: single intervals carry the wake-up noise.
                history.emplace_back(count, grid);
                while (history.size() > 2 && history.back().second - history.front().second > 2.0 * freq.QuadPart) history.pop_front();
                const auto& a = history.front();
                const auto& b = history.back();
                if (b.second - a.second > 0.5 * freq.QuadPart && b.first > a.first) period = (b.second - a.second) / (b.first - a.first);
            } else {
                grid = t;
                history.clear();
            }
            std::lock_guard<std::mutex> lock(mutex_);
            last_ = grid;
            period_ = period;
            // hysteresis: a few noisy intervals must not switch the pacing back and forth
            locked_ = period > 0 && spread < (locked_ ? 0.08 : 0.04);
        }
    }

    Microsoft::WRL::ComPtr<IDXGIOutput> output_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    double last_ = 0, period_ = 0;
    bool locked_ = false;
};
}  // namespace

struct Recorder::Pipeline {
    // capture (display GPU)
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    std::unique_ptr<CaptureSource> capture;
    ID3D11Texture2D* latest = nullptr;     // newest captured image (owned by `capture`)
    bool windowMode = false;
    HWND windowHwnd = nullptr;
    uint64_t captureLuid = 0;
    std::unique_ptr<VBlankClock> vblank;   // capture in step with the display's refresh (Settings::vsyncCapture)
    bool vfr = false;                      // variable frame rate (Settings::variableFps): no slot grid
    bool vfrFirst = true;                  // the next variable-rate frame is the file's first
    ComPtr<IMFSample> heldVideo;           // variable frame rate: the last encoded frame, waiting for its duration
    // conversion
    ComPtr<ID3D11VideoDevice> vdev;
    ComPtr<ID3D11VideoContext> vctx;
    ComPtr<ID3D11VideoContext1> vctx1;
    ComPtr<ID3D11VideoProcessorEnumerator> venum;
    ComPtr<ID3D11VideoProcessor> vp;
    ComPtr<ID3D11VideoProcessorInputView> ivIn;
    ComPtr<ID3D11Texture2D> convTarget;    // NV12/P010 for the CPU paths
    ComPtr<ID3D11VideoProcessorOutputView> convView;
    ComPtr<ID3D11Texture2D> staging;       // readback (capture GPU)
    // encoder GPU (cross-adapter path)
    ComPtr<ID3D11Device> encDev;
    ComPtr<ID3D11DeviceContext> encCtx;
    ComPtr<ID3D11Texture2D> upload;        // CPU-writable staging on the encoder GPU
    std::vector<PoolSurface> pool;         // encoder input surfaces
    FeedPath path = FeedPath::SystemMemory;
    VideoEncoder enc;
    // HDR desktop conversion
    bool convOn = false;
    ScRgbConverter conv;
    bool yuvShader = false;   // HDR10: shader RGB -> P010 instead of the Video Processor
    Bt2020YuvWriter yuv;
    // decorations (metrics panel, keys/mouse panel, pointer), drawn on a per-frame copy so a
    // static image never accumulates them
    ComPtr<ID3D11Texture2D> composite;
    bool decorReady = false;
    CompareCompositor cmp;                 // frame rate comparison (Settings::compare)
    bool cmpOn = false;
    uint32_t mainOut = 0;                  // comparison in separate files: the output the main encoder records
    std::vector<std::unique_ptr<Recorder::SideOut>> sides;
    FrameDecorator decor;
    OverlayPainter ovPainter;
    TextKit inputText;
    CursorPainter cursor;
    OverlayData overlayData;
    uint64_t overlayTick = 0;
    bool inputHeld = false;                // InputMonitor acquired by this recording
    POINT origin{};                        // desktop position of the captured display
    Settings look;                         // live copy of the decoration settings
    uint32_t lookVersion = ~0u;
    // muxing
    using Track = AudioTrackOut;
    ComPtr<IMFSinkWriter> writer;          // the video file (created at the first encoded frame)
    std::vector<ComPtr<IMFSinkWriter>> audioWriters;   // audio-only recordings
    std::vector<std::wstring> audioFiles;
    DWORD vidStream = 0;
    std::vector<Track> tracks;
    bool hasAudio = false, audioOnly = false;
    bool mixOnly = false;   // the container refused several audio tracks: only the mix is written
    std::vector<std::pair<size_t, ComPtr<IMFSample>>> pendingAudio;   // audio produced before the first video frame
    // audio
    AudioMixer mixer;
    uint32_t channels = 2;
    std::vector<float> audioFloat;
    std::vector<std::vector<float>> perSource;
    std::vector<int16_t> audioPcm;
    uint64_t audioWritten = 0;
    // geometry
    UINT srcW = 0, srcH = 0, outW = 0, outH = 0;
    double fps = 60;
    bool tenBit = false, hdr10 = false;
    bool fixHevcColour = true;   // patch the SPS VUI when the encoder leaves colour out
    std::wstring file;
    double sumFrameMs = 0;
};

namespace {

// Hands the complete AC-3 frames in `t.ac3Bytes` to the track's file or writer.
HRESULT EmitAc3(AudioTrackOut& t) {
    HRESULT hr = S_OK;
    if (t.raw) {
        if (fwrite(t.ac3Bytes.data(), 1, t.ac3Bytes.size(), t.raw.get()) != t.ac3Bytes.size()) hr = E_FAIL;
        t.ac3Bytes.clear();
        return hr;
    }
    constexpr LONGLONG kFrame = 1536LL * 10'000'000LL / kAudioRate;
    size_t off = 0;
    for (size_t fb; SUCCEEDED(hr) && (fb = Ac3FrameBytes(t.ac3Bytes.data() + off, t.ac3Bytes.size() - off)) != 0 &&
                    off + fb <= t.ac3Bytes.size();
         off += fb) {
        ComPtr<IMFMediaBuffer> buf;
        ComPtr<IMFSample> smp;
        if (FAILED(hr = MFCreateMemoryBuffer(static_cast<DWORD>(fb), &buf))) break;
        BYTE* dst = nullptr;
        buf->Lock(&dst, nullptr, nullptr);
        std::memcpy(dst, t.ac3Bytes.data() + off, fb);
        buf->Unlock();
        buf->SetCurrentLength(static_cast<DWORD>(fb));
        MFCreateSample(&smp);
        smp->AddBuffer(buf.Get());
        smp->SetSampleTime(static_cast<LONGLONG>(t.ac3Frames) * kFrame);
        smp->SetSampleDuration(kFrame);
        hr = t.writer->WriteSample(t.stream, smp.Get());
        ++t.ac3Frames;
    }
    t.ac3Bytes.erase(t.ac3Bytes.begin(), t.ac3Bytes.begin() + static_cast<std::ptrdiff_t>(off));
    return hr;
}

// Writes one block of 16-bit PCM to a track: as is, or through the track's AC-3 encoder.
HRESULT WriteTrack(AudioTrackOut& t, IMFSample* pcm, uint32_t channels) {
    if (!t.ac3) return t.writer->WriteSample(t.stream, pcm);
    ComPtr<IMFMediaBuffer> buf;
    BYTE* data = nullptr;
    DWORD len = 0;
    if (FAILED(pcm->ConvertToContiguousBuffer(&buf)) || FAILED(buf->Lock(&data, nullptr, &len))) return E_FAIL;
    const bool ok = t.ac3->Encode(reinterpret_cast<const int16_t*>(data), len / (2 * channels), t.ac3Bytes);
    buf->Unlock();
    return ok ? EmitAc3(t) : E_FAIL;
}

}  // namespace

Recorder::Recorder() = default;
Recorder::~Recorder() {
    Stop();
    if (convert_.joinable()) convert_.join();
}

// The status line of a running recording starts with "Recording" (or its Spanish form): recognised in both.
static bool IsRecordingStatus(const std::wstring& s) { return s.rfind(L"Recording", 0) == 0 || s.rfind(L"Grabando", 0) == 0; }

void Recorder::SetStatus(const std::wstring& s) {
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = s;
}
std::wstring Recorder::CurrentFile() { std::lock_guard<std::mutex> lock(mutex_); return file_; }
std::wstring Recorder::LastStatus() { std::lock_guard<std::mutex> lock(mutex_); return status_; }
RecorderStats Recorder::Stats() { std::lock_guard<std::mutex> lock(mutex_); return stats_; }
void Recorder::SetPaused(bool paused) { paused_ = paused; }
AudioMixer* Recorder::Mixer() { return pipe_ && pipe_->hasAudio ? &pipe_->mixer : nullptr; }

void Recorder::SetLiveSettings(const Settings& s) {
    std::lock_guard<std::mutex> lock(liveMutex_);
    live_ = s;
    ++liveVersion_;
}

std::wstring Recorder::TakeScreenshotResult() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::wstring r;
    r.swap(shotResult_);
    return r;
}

bool Recorder::Start(const Settings& s, const HwCaps& hw, Telemetry* telemetry, std::wstring& error) {
    Stop();
    if (convert_.joinable()) convert_.join();   // the previous recording may still be converting
    if (NeedsFfmpeg(s) && !FfmpegAvailable()) {
        error = trw(L"Este formato necesita ffmpeg.exe junto a OpenREC.exe, y no está.",
                    L"This format needs ffmpeg.exe next to OpenREC.exe, and it is missing.");
        return false;
    }
    // ffmpeg formats: record an MP4 with AAC, and convert it when the recording stops (see ConvertJobs).
    finalSettings_ = s;
    settings_ = s;
    if (NeedsFfmpeg(s)) {
        settings_.container = Container::MP4;
        // MP3 cannot be written into the MP4 by Media Foundation: it is encoded from AAC (lossy again).
        // The lossless and AC-3 codecs go into the MP4 as they are, so the conversion copies them.
        if (s.audioCodec == AudioCodec::MP3) settings_.audioCodec = AudioCodec::AAC;
    }
    // Windows' fragmented-MP4 sink only takes H.264. HEVC goes to MPEG-PS instead (also readable after
    // a crash); AV1 to a regular MP4.
    if (settings_.container == Container::FragmentedMP4 && settings_.codec != VideoCodec::H264)
        settings_.container = settings_.codec == VideoCodec::HEVC ? Container::MPEGPS : Container::MP4;
    telemetry_ = telemetry;
    paused_ = false;
    stop_ = false;
    captureHwnd_ = nullptr;
    targetPid_ = 0;
    SetStatus(L"");
    SetLiveSettings(s);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shotResult_.clear();
    }
    shotRequested_ = false;
    pipe_ = std::make_unique<Pipeline>();
    Pipeline& p = *pipe_;
    p.fps = std::clamp(s.RecordingFps(), 1.0, kMaxFps);   // a comparison runs at its highest rate
    // Variable frame rate: one frame per new image, stamped with when it was presented; `fps` is the most
    // it takes. In a comparison each output still takes images at its own rate, and the video (or each
    // file) holds them at the times they were presented.
    p.vfr = s.variableFps;
    auto fail = [&](const std::wstring& msg) { error = msg; pipe_.reset(); return false; };
    if (s.recordKind == RecordKind::AudioOnly) return StartAudioOnly(s, error);

    // ---- capture ----------------------------------------------------------------------
    // Window capture runs on the GPU of the display that shows the window (its HDR state decides
    // the capture format, like for display capture).
    HWND hwnd = nullptr;
    std::wstring sourceName;
    uint32_t displayIndex = s.monitorIndex;
    p.windowMode = s.captureMode == CaptureMode::Window;
    if (p.windowMode) {
        hwnd = FindCaptureWindow(s.windowExe, s.windowTitle);
        if (!hwnd) return fail(trw(L"No se encontró la ventana: ", L"Window not found: ") + (s.windowTitle.empty() ? s.windowExe : s.windowTitle) + trw(L" (¿está abierta?)", L" (is it open?)"));
        displayIndex = DisplayIndexForWindow(hwnd);
        wchar_t title[256] = {};
        GetWindowTextW(hwnd, title, 256);
        sourceName = title;
    } else {
        sourceName = L"Display " + std::to_wstring(s.monitorIndex + 1);
    }
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    if (!FindOutput(displayIndex, adapter, output)) return fail(trw(L"No se encontró la pantalla seleccionada", L"Selected display not found"));
    DXGI_ADAPTER_DESC1 ad{};
    adapter->GetDesc1(&ad);
    p.captureLuid = PackLuid(ad.AdapterLuid);
    p.windowHwnd = hwnd;
    {
        DXGI_OUTPUT_DESC od{};
        output->GetDesc(&od);
        p.origin = POINT{od.DesktopCoordinates.left, od.DesktopCoordinates.top};
    }
    HRESULT hr = CreateDevice(adapter.Get(), p.dev, p.ctx);
    if (FAILED(hr)) return fail(trw(L"Falló el dispositivo D3D11 ", L"D3D11 device failed ") + Hex(hr));

    // With Windows HDR on, capture FP16 scRGB (8-bit would be a clipped copy); on SDR displays
    // BGRA8, FP16 would only cost bandwidth.
    bool displayHdr = false;
    ComPtr<IDXGIOutput6> out6;
    if (SUCCEEDED(output.As(&out6))) {
        DXGI_OUTPUT_DESC1 d1{};
        out6->GetDesc1(&d1);
        displayHdr = d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    }
    std::wstring capErr;
    std::wstring note;
    if (p.windowMode && s.gameCapture) {
        // Game capture (Present hook): the game keeps Independent Flip / VRR. Opened on the GPU the game
        // renders on; any failure falls back to window capture (WGC).
        std::wstring gameErr;
        LUID gameLuid{};
        p.capture = CreateGameCapture(p.dev.Get(), hwnd, displayHdr, s.gameCaptureFrameGen, gameErr, &gameLuid);
        if (!p.capture && (gameLuid.LowPart || gameLuid.HighPart) && PackLuid(gameLuid) != p.captureLuid) {
            ComPtr<IDXGIFactory4> f4;
            ComPtr<IDXGIAdapter1> gameAdapter;
            ComPtr<ID3D11Device> gdev;
            ComPtr<ID3D11DeviceContext> gctx;
            if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f4))) && SUCCEEDED(f4->EnumAdapterByLuid(gameLuid, IID_PPV_ARGS(&gameAdapter))) &&
                SUCCEEDED(CreateDevice(gameAdapter.Get(), gdev, gctx))) {
                gameErr.clear();
                p.capture = CreateGameCapture(gdev.Get(), hwnd, displayHdr, s.gameCaptureFrameGen, gameErr, nullptr);
                if (p.capture) {
                    p.dev = gdev;
                    p.ctx = gctx;
                    p.captureLuid = PackLuid(gameLuid);
                }
            }
        }
        if (p.capture) {
            note = trw(L"Captura de juego (", L"Game capture (") + p.capture->Describe() + L")";
        } else {
            note = trw(L"Captura de juego no disponible: ", L"Game capture unavailable: ") + gameErr +
                           trw(L". Se graba con captura de ventana (WGC).", L". Recording with window capture (WGC).");
            SetStatus(note);
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        captureNote_ = note;
    }
    if (!p.capture)
        p.capture = p.windowMode ? CreateWindowCapture(p.dev.Get(), hwnd, displayHdr || forceFp16Capture, capErr)
                                 : CreateDisplayCapture(p.dev.Get(), output.Get(), displayHdr || forceFp16Capture, capErr,
                                                        s.duplicationCapture);
    if (!p.capture) return fail(capErr);
    p.latest = p.capture->Latest();
    // Frame pacing locked to the display: only when recording at or below its refresh rate (above
    // it frames repeat anyway, and waiting for the middle of an interval would make slots late).
    // Windows.Graphics.Capture only (window or display): Desktop Duplication delivers its frames with
    // its own jitter and measured worse locked (about 30 % uneven steps) than free-running (about 14 %).
    if (s.vsyncCapture && !p.vfr && p.capture->Wgc()) {
        DXGI_OUTPUT_DESC od{};
        output->GetDesc(&od);
        const uint32_t hz = DisplayRefreshHz(od.DeviceName);
        if (!hz || p.fps <= hz) {
            p.vblank = std::make_unique<VBlankClock>();
            p.vblank->Start(output.Get());
        }
    }
    p.srcW = p.capture->Width();
    p.srcH = p.capture->Height();
    if (s.compare == CompareLayout::Grid) {   // full-size grid: two images wide, one or two high
        p.srcW *= 2;
        if (s.compareCount > 2) p.srcH *= 2;
    }
    const bool inputFP16 = p.capture->Fp16();
    D3D11_TEXTURE2D_DESC ld{};
    p.latest->GetDesc(&ld);
    captureHwnd_ = hwnd;
    targetPid_ = p.capture->TargetPid();

    // ---- encoder choice and colour format --------------------------------------------
    const EncoderInfo* info = ChooseEncoder(s, hw, p.captureLuid, error);
    if (!info) { pipe_.reset(); return false; }
    const bool canTenBit = s.codec != VideoCodec::H264;
    p.hdr10 = canTenBit && ((s.hdr && inputFP16) || forceHdrOutput);
    p.tenBit = canTenBit && (s.tenBit || p.hdr10);

    const Size canvas = ComputeCanvas(p.srcW, p.srcH, s.outputHeight, s.aspect);
    p.outW = canvas.w;
    p.outH = canvas.h;
    {   // encoder size limits (H.264 level 6.2: 4096 per side on every vendor; HEVC / AV1: 8192)
        const UINT maxSide = s.codec == VideoCodec::H264 ? 4096 : 8192;
        if (p.outW > maxSide || p.outH > maxSide)
            return fail(std::to_wstring(p.outW) + L"×" + std::to_wstring(p.outH) +
                        trw(L": demasiado grande para ", L": too large for ") + (s.codec == VideoCodec::H264 ? L"H.264" : L"HEVC / AV1") +
                        trw(L" (máximo ", L" (maximum ") + std::to_wstring(maxSide) + trw(L" por lado). Baja la resolución",
                                                                                         L" per side). Lower the resolution") +
                        (s.codec == VideoCodec::H264 ? trw(L" o usa HEVC / AV1.", L" or use HEVC / AV1.") : L"."));
    }
    const RECT dst = FitInside(p.srcW, p.srcH, canvas);

    // Encoder device: the capture GPU when the encoder lives there (zero-copy), otherwise its own GPU.
    ID3D11Device* encoderDevice = nullptr;
    if (info->hardware) {
        if (info->adapterLuid == p.captureLuid || info->adapterLuid == 0) {
            encoderDevice = p.dev.Get();
            p.path = FeedPath::ZeroCopy;
        } else {
            ComPtr<IDXGIFactory4> f4;
            ComPtr<IDXGIAdapter1> encAdapter;
            LUID luid{static_cast<DWORD>(info->adapterLuid & 0xFFFFFFFF), static_cast<LONG>(info->adapterLuid >> 32)};
            if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f4))) || FAILED(f4->EnumAdapterByLuid(luid, IID_PPV_ARGS(&encAdapter))) ||
                FAILED(CreateDevice(encAdapter.Get(), p.encDev, p.encCtx)))
                return fail(trw(L"No se pudo abrir la GPU del codificador", L"Could not open the encoder's GPU"));
            encoderDevice = p.encDev.Get();
            p.path = FeedPath::CrossAdapter;
        }
    }

    EncoderConfig ec;
    ec.codec = s.codec;
    ec.width = p.outW;
    ec.height = p.outH;
    ec.fps = p.fps;
    ec.tenBit = p.tenBit;
    ec.hdr10 = p.hdr10;
    ec.rateControl = s.rateControl;
    ec.bitrateKbps = s.bitrateKbps;
    ec.quality = s.qualityLevel;
    std::wstring encErr;
    if (!p.enc.Open(static_cast<IMFActivate*>(info->activate), encoderDevice, ec, encErr))
        return fail(info->friendlyName + L": " + encErr);
    if (!p.enc.UsesD3D()) p.path = FeedPath::SystemMemory;   // MFT not D3D11-aware: feed CPU memory
    p.enc.onOutput = [this](IMFSample* smp) { return OnEncoded(smp); };

    // ---- conversion: Video Processor on the capture GPU ---------------------------------
    p.dev.As(&p.vdev);
    p.ctx.As(&p.vctx);
    p.ctx.As(&p.vctx1);
    if (!p.vdev || !p.vctx || !p.vctx1) return fail(trw(L"Video Processor no disponible", L"Video Processor not available"));
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    RateRatio(p.fps, cd.InputFrameRate.Numerator, cd.InputFrameRate.Denominator);
    cd.InputWidth = p.srcW;
    cd.InputHeight = p.srcH;
    cd.OutputFrameRate = cd.InputFrameRate;
    cd.OutputWidth = p.outW;
    cd.OutputHeight = p.outH;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(p.vdev->CreateVideoProcessorEnumerator(&cd, &p.venum)) || FAILED(p.vdev->CreateVideoProcessor(p.venum.Get(), 0, &p.vp)))
        return fail(trw(L"Falló la creación del Video Processor", L"Video Processor creation failed"));

    // Decorations (pointer, metrics, keys) are drawn on a per-frame copy so a static image never
    // accumulates them. They can be switched on and off while recording.
    ID3D11Texture2D* vpInput = p.latest;
    {
        std::wstring decErr;
        D3D11_TEXTURE2D_DESC cdsc = ld;
        cdsc.Width = p.srcW;    // the grid's canvas, or the captured image
        cdsc.Height = p.srcH;
        cdsc.BindFlags |= D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        cdsc.MiscFlags = 0;
        p.decorReady = p.decor.Init(p.dev.Get(), decErr) && p.ovPainter.Init(decErr) && p.inputText.Init(decErr) &&
                       SUCCEEDED(p.dev->CreateTexture2D(&cdsc, nullptr, &p.composite));
        if (p.decorReady) vpInput = p.composite.Get();
        else SetStatus(trw(L"Dibujo de overlay / puntero no disponible: ", L"Overlay / pointer drawing unavailable: ") + decErr);
        if (s.compare != CompareLayout::Off) {   // frame rate comparison: composed before the decorations
            if (!p.decorReady) return fail(trw(L"Comparación de fotogramas no disponible: ", L"Frame rate comparison unavailable: ") + decErr);
            if (!p.cmp.Init(p.dev.Get(), ld, s.compare, s.compareCount, s.compareFps, p.fps, decErr)) return fail(decErr);
            p.cmpOn = true;
        }
    }

    // FP16 scRGB is not a Video Processor input format on every GPU: convert it with a shader first.
    if (inputFP16) {
        DXGI_OUTPUT_DESC od{};
        output->GetDesc(&od);
        std::wstring convErr;
        if (!p.conv.Init(p.dev.Get(), p.hdr10, p.srcW, p.srcH, SdrWhiteNits(od.DeviceName), convErr)) return fail(convErr);
        p.convOn = true;
        vpInput = p.conv.Output();
        if (p.hdr10) {
            if (!p.yuv.Init(p.dev.Get(), p.conv.Output(), p.outW, p.outH, dst, convErr)) return fail(convErr);
            p.yuvShader = true;
        }
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    hr = p.vdev->CreateVideoProcessorInputView(vpInput, p.venum.Get(), &ivd, &p.ivIn);
    if (FAILED(hr)) return fail(trw(L"Falló la vista de entrada del Video Processor ", L"Video Processor input view failed ") + Hex(hr));

    const DXGI_COLOR_SPACE_TYPE inCS = (inputFP16 && p.hdr10) ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                                              : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    const DXGI_COLOR_SPACE_TYPE outCS = p.hdr10 ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    p.vctx1->VideoProcessorSetStreamColorSpace1(p.vp.Get(), 0, inCS);
    p.vctx1->VideoProcessorSetOutputColorSpace1(p.vp.Get(), outCS);
    RECT srcRect{0, 0, (LONG)p.srcW, (LONG)p.srcH};
    RECT outRect{0, 0, (LONG)p.outW, (LONG)p.outH};
    p.vctx->VideoProcessorSetStreamSourceRect(p.vp.Get(), 0, TRUE, &srcRect);
    p.vctx->VideoProcessorSetStreamDestRect(p.vp.Get(), 0, TRUE, &dst);
    p.vctx->VideoProcessorSetOutputTargetRect(p.vp.Get(), TRUE, &outRect);
    p.vctx->VideoProcessorSetStreamAutoProcessingMode(p.vp.Get(), 0, FALSE);   // no driver "enhancements"

    const DXGI_FORMAT yuvFormat = p.tenBit ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = p.outW;
    td.Height = p.outH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = yuvFormat;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (p.path != FeedPath::ZeroCopy) {
        if (FAILED(p.dev->CreateTexture2D(&td, nullptr, &p.convTarget))) return fail(trw(L"No se pudo crear el destino de conversión", L"Could not create conversion target"));
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
        ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(p.vdev->CreateVideoProcessorOutputView(p.convTarget.Get(), p.venum.Get(), &ovd, &p.convView)))
            return fail(trw(L"Falló la vista de salida del Video Processor", L"Video Processor output view failed"));
        D3D11_TEXTURE2D_DESC sd = td;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(p.dev->CreateTexture2D(&sd, nullptr, &p.staging))) return fail(trw(L"No se pudo crear la textura de lectura", L"Could not create readback texture"));
    }
    if (p.path == FeedPath::CrossAdapter) {
        D3D11_TEXTURE2D_DESC ud = td;
        ud.Usage = D3D11_USAGE_STAGING;
        ud.BindFlags = 0;
        ud.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(p.encDev->CreateTexture2D(&ud, nullptr, &p.upload))) return fail(trw(L"No se pudo crear la textura de subida", L"Could not create upload texture"));
    }

    // ---- output file, audio -------------------------------------------------------------
    // An ffmpeg recording writes "<name>-rec.mp4"; the converted file takes the name without "-rec".
    p.file = s.ResolvedOutputDir() + L"\\" + FileStamp() + (NeedsFfmpeg(s) ? L"-rec" : L"") + ContainerExt(settings_.container);
    if (s.compare == CompareLayout::Files) {
        // One file per output, named after its rate; the fastest one goes through the main encoder.
        const std::wstring ext = ContainerExt(settings_.container);
        const std::wstring stem = p.file.substr(0, p.file.size() - ext.size());
        auto name = [&](uint32_t i) {
            return stem + L"_" + std::to_wstring(i + 1) + L"-" + FromUtf8(RateText(p.cmp.Fps(i))) + L"fps" + ext;
        };
        for (uint32_t i = 1; i < p.cmp.Count(); ++i)
            if (p.cmp.Fps(i) > p.cmp.Fps(p.mainOut)) p.mainOut = i;
        p.file = name(p.mainOut);
        for (uint32_t i = 0; i < p.cmp.Count(); ++i) {
            if (i == p.mainOut) continue;
            auto o = std::make_unique<SideOut>();
            o->output = i;
            o->fps = p.cmp.Fps(i);
            o->file = name(i);
            EncoderConfig sc = ec;
            sc.fps = o->fps;
            ComPtr<IMFActivate> fresh;
            fresh.Attach(FreshActivate(*info));   // its own encoder instance (one activate gives out one)
            if (!fresh) return fail(trw(L"Salida ", L"Output ") + std::to_wstring(i + 1) + L": " + info->friendlyName +
                                    trw(L": no se pudo abrir otra instancia", L": could not open another instance"));
            if (!o->enc.Open(fresh.Get(), encoderDevice, sc, encErr))
                return fail(trw(L"Salida ", L"Output ") + std::to_wstring(i + 1) + L": " + info->friendlyName + L": " + encErr);
            SideOut* raw = o.get();
            o->enc.onOutput = [this, raw](IMFSample* smp) { return OnSideEncoded(*raw, smp); };
            p.sides.push_back(std::move(o));
        }
    }

    p.channels = s.audioChannels;
    if (s.audioCodec == AudioCodec::AC3 && p.channels > 6) p.channels = 6;   // AC-3: 5.1 at most (the mixer downmixes)
    p.hasAudio = HasAudio(s.recordKind) && !s.audioSources.empty();   // "video only": no track, no mixer
    if (p.hasAudio) {
        std::vector<std::wstring> audioErrors;
        p.mixer.Start(s.audioSources, p.channels, targetPid_, audioErrors);
        std::wstring joined;
        for (const auto& e : audioErrors) joined += (joined.empty() ? L"" : L"; ") + e;
        if (!joined.empty()) SetStatus(L"Audio: " + joined);
    }
    if (telemetry_) {
        telemetry_->SetTarget(targetPid_);
        telemetry_->ResetSession();
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        file_ = p.file;
        stats_ = RecorderStats{};
        stats_.source = sourceName;
        stats_.encoder = info->friendlyName;
        stats_.path = p.path;
        stats_.width = p.outW;
        stats_.height = p.outH;
        stats_.fps = p.fps;
        stats_.variableFps = p.vfr;
        stats_.tenBit = p.tenBit;
        stats_.hdr10 = p.hdr10;
        stats_.audioChannels = p.hasAudio ? p.channels : 0;
        if (status_.empty())
            status_ = std::wstring(trw(L"Grabando ", L"Recording ")) + std::wstring(ShortName(s.codec)) + (p.hdr10 ? L" HDR10" : p.tenBit ? L" 10-bit" : L"") +
                      L" " + std::to_wstring(p.outW) + L"x" + std::to_wstring(p.outH) + L" @ " + FromUtf8(RateText(p.fps)) +
                      std::wstring(trw(L" fps con ", L" fps with ")) + info->friendlyName + L" (" + ToString(p.path) + L")";
    }
    running_ = true;
    thread_ = std::thread([this] { Worker(); });
    return true;
}

HRESULT Recorder::CreateMuxer(IMFSample* first) {
    Pipeline& p = *pipe_;
    ComPtr<IMFMediaType> cur, vt;
    HRESULT hr = p.enc.CurrentOutputType(&cur);
    if (FAILED(hr)) return hr;
    MFCreateMediaType(&vt);
    cur->CopyAllItems(vt.Get());
    MFSetAttributeSize(vt.Get(), MF_MT_FRAME_SIZE, p.outW, p.outH);
    SetFrameRate(vt.Get(), p.fps);

    UINT32 blobSize = 0;
    if (settings_.codec == VideoCodec::HEVC && p.fixHevcColour && SUCCEEDED(vt->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blobSize)) &&
        blobSize > 0) {
        std::vector<uint8_t> blob(blobSize), fixed;
        vt->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, blob.data(), blobSize, nullptr);
        if (PatchHevcColour(blob.data(), blob.size(), HevcColourFor(p.hdr10), fixed))
            vt->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, fixed.data(), static_cast<UINT32>(fixed.size()));
    }
    blobSize = 0;
    if (FAILED(vt->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blobSize)) || blobSize == 0) {
        ComPtr<IMFMediaBuffer> buf;
        if (SUCCEEDED(first->ConvertToContiguousBuffer(&buf))) {
            BYTE* data = nullptr;
            DWORD len = 0;
            if (SUCCEEDED(buf->Lock(&data, nullptr, &len))) {
                std::vector<uint8_t> hdr = settings_.codec == VideoCodec::AV1 ? ExtractAv1SequenceHeader(data, len)
                                                                               : ExtractParameterSets(data, len, settings_.codec);
                buf->Unlock();
                if (!hdr.empty()) vt->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, hdr.data(), static_cast<UINT32>(hdr.size()));
            }
        }
    }

    hr = CreateWriter(p.file, ContainerGuid(settings_.container), p.writer, settings_.faststart);
    if (FAILED(hr)) { SetStatus(L"Could not create the output file " + Hex(hr)); return hr; }
    hr = p.writer->AddStream(vt.Get(), &p.vidStream);
    if (SUCCEEDED(hr)) hr = p.writer->SetInputMediaType(p.vidStream, vt.Get(), nullptr);
    if (FAILED(hr)) { SetStatus(L"The file writer rejected the video stream " + Hex(hr)); return hr; }

    if (p.hasAudio) {
        hr = AddAudioTracks(p.writer.Get(), true);
        if (FAILED(hr)) {
            // The sink writer cannot drop a stream once added: start over, first with the mix as the
            // only track (MPEG-PS takes a single audio stream), then without audio.
            p.writer.Reset();
            p.tracks.clear();
            if (!p.mixOnly && settings_.audioTracks != AudioTracks::Mix) {
                p.mixOnly = true;
                SetStatus(trw(L"Este contenedor admite una sola pista de audio: se graba solo la mezcla ",
                              L"This container holds a single audio track: only the mix is recorded ") + Hex(hr));
                p.pendingAudio.clear();   // track indices change: the first few ms are dropped
                return CreateMuxer(first);
            }
            SetStatus(std::wstring(trw(L"Audio desactivado: ", L"Audio disabled: ")) + AudioCodecName(settings_.audioCodec) + L" " + std::to_wstring(p.channels) +
                      std::wstring(trw(L" canales no admitidos por este contenedor ", L" ch not supported by this container ")) + Hex(hr));
            p.hasAudio = false;
            p.pendingAudio.clear();
            return CreateMuxer(first);
        }
    }
    hr = p.writer->BeginWriting();
    if (FAILED(hr)) { SetStatus(std::wstring(trw(L"El escritor de archivos no pudo iniciarse ", L"The file writer failed to start ")) + Hex(hr)); return hr; }
    for (auto& [track, smp] : p.pendingAudio)
        if (track < p.tracks.size()) WriteTrack(p.tracks[track], smp.Get(), p.channels);
    p.pendingAudio.clear();
    return S_OK;
}

// Adds the configured audio tracks (the mix and / or one per source) to `writerPtr`.
HRESULT Recorder::AddAudioTracks(void* writerPtr, bool videoFile) {
    Pipeline& p = *pipe_;
    auto* writer = static_cast<IMFSinkWriter*>(writerPtr);
    std::vector<int> sources;
    const AudioTracks tracks = p.mixOnly ? AudioTracks::Mix : settings_.audioTracks;
    if (tracks != AudioTracks::Sources || p.mixer.SourceCount() == 0) sources.push_back(-1);
    if (tracks != AudioTracks::Mix)
        for (size_t i = 0; i < p.mixer.SourceCount(); ++i) sources.push_back(static_cast<int>(i));
    const AudioOut out = videoFile ? AudioOutFor(settings_.audioCodec) : AudioOutFor(settings_.audioFile);
    for (int src : sources) {
        AudioTrackOut t;
        t.writer = writer;
        t.source = src;
        uint32_t kbps = settings_.aacBitrateKbps;
        if (out == AudioOut::AC3) {
            std::wstring err;
            t.ac3 = std::make_shared<Ac3Encoder>();
            if (!t.ac3->Open(p.channels, kAudioRate, settings_.ac3BitrateKbps, Ac3Backend::Auto, err)) {
                SetStatus(L"AC-3: " + err);
                return E_FAIL;
            }
            kbps = t.ac3->Kbps();
        }
        ComPtr<IMFMediaType> aout = EncodedAudioType(out, p.channels, kbps);
        ComPtr<IMFMediaType> ain = out == AudioOut::AC3 ? aout : PcmType(p.channels);   // AC-3: muxed as is
        if (!aout) return MF_E_INVALIDMEDIATYPE;
        HRESULT hr = writer->AddStream(aout.Get(), &t.stream);
        if (FAILED(hr)) return hr;
        hr = writer->SetInputMediaType(t.stream, ain.Get(), nullptr);
        if (FAILED(hr)) return hr;
        p.tracks.push_back(std::move(t));
    }
    return S_OK;
}

bool Recorder::StartAudioOnly(const Settings& s, std::wstring& error) {
    Pipeline& p = *pipe_;
    auto fail = [&](const std::wstring& msg) { error = msg; pipe_.reset(); return false; };
    if (s.audioSources.empty()) return fail(trw(L"No hay fuentes de audio: agrega una en Audio.", L"No audio sources: add one in Audio."));
    p.audioOnly = true;
    p.hasAudio = true;
    p.channels = s.audioFile == AudioFileFormat::MP3 ? 2 : s.audioChannels;   // MP3 is stereo only
    if ((s.audioFile == AudioFileFormat::M4A_AAC || s.audioFile == AudioFileFormat::AC3) && p.channels > 6) p.channels = 6;   // 5.1 max
    const bool rawAc3 = s.audioFile == AudioFileFormat::AC3;
    std::vector<std::wstring> audioErrors;
    p.mixer.Start(s.audioSources, p.channels, 0, audioErrors);
    std::wstring joined;
    for (const auto& e : audioErrors) joined += (joined.empty() ? L"" : L"; ") + e;
    if (!joined.empty()) SetStatus(L"Audio: " + joined);

    const std::wstring base = s.ResolvedOutputDir() + L"\\" + FileStamp();
    const std::wstring ext = AudioFileExt(s.audioFile);
    const bool multiTrackFile = s.audioFile == AudioFileFormat::M4A_AAC || s.audioFile == AudioFileFormat::M4A_ALAC;
    const bool perSource = s.audioTracks != AudioTracks::Mix;
    HRESULT hr = S_OK;
    if (rawAc3) {
        // Raw .ac3 (no Media Foundation sink): one file per track, encoded and written by OpenRec.
        std::vector<int> sources;
        if (s.audioTracks != AudioTracks::Sources) sources.push_back(-1);
        if (perSource)
            for (size_t i = 0; i < p.mixer.SourceCount(); ++i) sources.push_back(static_cast<int>(i));
        for (int src : sources) {
            AudioTrackOut t;
            t.source = src;
            t.rawPath = sources.size() == 1 ? base + ext : base + L"_" + (src < 0 ? std::wstring(L"mix") : FilePart(p.mixer.SourceLabel(src))) + ext;
            std::wstring err;
            t.ac3 = std::make_shared<Ac3Encoder>();
            if (!t.ac3->Open(p.channels, kAudioRate, s.ac3BitrateKbps, Ac3Backend::Auto, err)) return fail(L"AC-3: " + err);
            FILE* f = nullptr;
            if (_wfopen_s(&f, t.rawPath.c_str(), L"wb") != 0 || !f)
                return fail(std::wstring(trw(L"No se pudo crear el archivo de audio ", L"Could not create the audio file ")) + t.rawPath);
            t.raw.reset(f, [](FILE* x) { fclose(x); });
            p.audioFiles.push_back(t.rawPath);
            p.tracks.push_back(std::move(t));
        }
        p.file = p.audioFiles.front();
    } else if (multiTrackFile || !perSource) {
        ComPtr<IMFSinkWriter> w;
        p.file = base + ext;
        const wchar_t* step = L"create";
        hr = CreateWriter(p.file, ContainerGuid(s.audioFile), w);
        if (SUCCEEDED(hr)) { step = L"tracks"; hr = AddAudioTracks(w.Get(), false); }
        if (SUCCEEDED(hr)) { step = L"begin"; hr = w->BeginWriting(); }
        if (FAILED(hr))
            return fail(std::wstring(trw(L"No se pudo crear el archivo de audio ", L"Could not create the audio file ")) + Hex(hr) + L" (" + step + L")");
        p.audioWriters.push_back(w);
        p.audioFiles.push_back(p.file);
    } else {
        // formats with a single track: one file per track
        std::vector<int> sources;
        if (s.audioTracks == AudioTracks::MixAndSources) sources.push_back(-1);
        for (size_t i = 0; i < p.mixer.SourceCount(); ++i) sources.push_back(static_cast<int>(i));
        for (int src : sources) {
            const std::wstring name = base + L"_" + (src < 0 ? std::wstring(L"mix") : FilePart(p.mixer.SourceLabel(src))) + ext;
            ComPtr<IMFSinkWriter> w;
            hr = CreateWriter(name, ContainerGuid(s.audioFile), w);
            ComPtr<IMFMediaType> aout = EncodedAudioType(AudioOutFor(s.audioFile), p.channels, s.aacBitrateKbps), ain = PcmType(p.channels);
            DWORD idx = 0;
            if (SUCCEEDED(hr) && !aout) hr = MF_E_INVALIDMEDIATYPE;
            if (SUCCEEDED(hr)) hr = w->AddStream(aout.Get(), &idx);
            if (SUCCEEDED(hr)) hr = w->SetInputMediaType(idx, ain.Get(), nullptr);
            if (SUCCEEDED(hr)) hr = w->BeginWriting();
            if (FAILED(hr)) return fail(std::wstring(trw(L"No se pudo crear el archivo de audio ", L"Could not create the audio file ")) + Hex(hr));
            AudioTrackOut t;
            t.writer = w.Get();
            t.stream = idx;
            t.source = src;
            p.tracks.push_back(std::move(t));
            p.audioWriters.push_back(w);
            p.audioFiles.push_back(name);
        }
        p.file = p.audioFiles.front();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        file_ = p.file;
        stats_ = RecorderStats{};
        stats_.source = trw(L"Solo audio", L"Audio only");
        stats_.encoder = std::wstring(AudioFileExt(s.audioFile)).substr(1);
        if (rawAc3 && !p.tracks.empty())
            stats_.encoder = std::wstring(L"AC-3 ") + p.tracks.front().ac3->BackendName() + L" " + std::to_wstring(p.tracks.front().ac3->Kbps()) + L" kbit/s";
        stats_.audioChannels = p.channels;
        if (status_.empty()) status_ = std::wstring(trw(L"Grabando audio en ", L"Recording audio to ")) + p.file;
    }
    running_ = true;
    thread_ = std::thread([this] { AudioWorker(); });
    return true;
}

void Recorder::AudioWorker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD mmIndex = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Audio", &mmIndex);
    Pipeline& p = *pipe_;
    auto last = std::chrono::steady_clock::now();
    double activeSeconds = 0;
    while (!stop_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - last).count();
        last = now;
        if (paused_) {
            p.mixer.Clear();
            continue;
        }
        activeSeconds += dt;
        // pulled AudioSource::kLatencyFrames late so the sources' jitter buffers are full (no clicks)
        const double t = activeSeconds * kAudioRate - AudioSource::kLatencyFrames;
        const uint64_t target = t > 0 ? static_cast<uint64_t>(t) : 0;
        if (target > p.audioWritten) WriteAudioFrames(static_cast<size_t>(std::min<uint64_t>(target - p.audioWritten, kAudioRate)));
        std::lock_guard<std::mutex> lock(mutex_);
        stats_.seconds = activeSeconds;
    }
    if (mm) AvRevertMmThreadCharacteristics(mm);
    running_ = false;
    CoUninitialize();
}

namespace {
// Variable frame rate: each encoded frame is written once the next one is there, which gives its real
// duration (the fragmented MP4 sink times every fragment from the durations, not the timestamps).
// next == nullptr: the last frame (keeps its nominal duration).
HRESULT WriteHeld(ComPtr<IMFSample>& held, IMFSample* next, const std::function<HRESULT(IMFSample*)>& write) {
    ComPtr<IMFSample> prev = std::move(held);
    held = next;
    if (!prev) return S_OK;
    LONGLONG a = 0, b = 0;
    if (next && SUCCEEDED(prev->GetSampleTime(&a)) && SUCCEEDED(next->GetSampleTime(&b)) && b > a) prev->SetSampleDuration(b - a);
    return write(prev.Get());
}
} // namespace

HRESULT Recorder::WriteMainVideo(IMFSample* sample) {
    Pipeline& p = *pipe_;
    HRESULT hr = p.writer->WriteSample(p.vidStream, sample);
    if (SUCCEEDED(hr)) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++stats_.framesMuxed;
    }
    return hr;
}

HRESULT Recorder::OnEncoded(IMFSample* sample) {
    Pipeline& p = *pipe_;
    ComPtr<IMFSample> patched;
    if (settings_.codec == VideoCodec::HEVC && p.fixHevcColour) {
        UINT32 key = 1;
        sample->GetUINT32(MFSampleExtension_CleanPoint, &key);   // parameter sets come with keyframes
        if (key && (patched = PatchSampleColour(sample, p.hdr10))) sample = patched.Get();
    }
    if (!p.writer) {
        HRESULT hr = CreateMuxer(sample);
        if (FAILED(hr)) return hr;
    }
    if (p.vfr) return WriteHeld(p.heldVideo, sample, [this](IMFSample* s) { return WriteMainVideo(s); });
    return WriteMainVideo(sample);
}

// An encoded frame of a comparison output in its own file. Its file is opened once the main file exists,
// so the audio tracks keep their order (the main file's first); it then gets the same audio tracks.
HRESULT Recorder::OnSideEncoded(SideOut& o, IMFSample* sample) {
    Pipeline& p = *pipe_;
    ComPtr<IMFSample> patched;
    if (settings_.codec == VideoCodec::HEVC && p.fixHevcColour) {
        UINT32 key = 1;
        sample->GetUINT32(MFSampleExtension_CleanPoint, &key);
        if (key && (patched = PatchSampleColour(sample, p.hdr10))) sample = patched.Get();
    }
    if (!o.writer) {
        if (!p.writer) {   // main file not there yet: keep it for later
            o.early.emplace_back(sample);
            return S_OK;
        }
        ComPtr<IMFMediaType> cur, vt;
        HRESULT hr = o.enc.CurrentOutputType(&cur);
        if (FAILED(hr)) return hr;
        MFCreateMediaType(&vt);
        cur->CopyAllItems(vt.Get());
        MFSetAttributeSize(vt.Get(), MF_MT_FRAME_SIZE, p.outW, p.outH);
        SetFrameRate(vt.Get(), o.fps);
        UINT32 blobSize = 0;
        if (settings_.codec == VideoCodec::HEVC && p.fixHevcColour && SUCCEEDED(vt->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blobSize)) &&
            blobSize > 0) {
            std::vector<uint8_t> blob(blobSize), fixed;
            vt->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, blob.data(), blobSize, nullptr);
            if (PatchHevcColour(blob.data(), blob.size(), HevcColourFor(p.hdr10), fixed))
                vt->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, fixed.data(), static_cast<UINT32>(fixed.size()));
        }
        blobSize = 0;
        IMFSample* first = o.early.empty() ? sample : o.early.front().Get();
        if (FAILED(vt->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blobSize)) || blobSize == 0) {
            ComPtr<IMFMediaBuffer> buf;
            if (SUCCEEDED(first->ConvertToContiguousBuffer(&buf))) {
                BYTE* data = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(buf->Lock(&data, nullptr, &len))) {
                    std::vector<uint8_t> hdr = settings_.codec == VideoCodec::AV1 ? ExtractAv1SequenceHeader(data, len)
                                                                                   : ExtractParameterSets(data, len, settings_.codec);
                    buf->Unlock();
                    if (!hdr.empty()) vt->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, hdr.data(), static_cast<UINT32>(hdr.size()));
                }
            }
        }
        for (int attempt = 0; attempt < 2 && !o.writer; ++attempt) {
            const bool withAudio = attempt == 0 && p.hasAudio;
            hr = CreateWriter(o.file, ContainerGuid(settings_.container), o.writer, settings_.faststart);
            if (FAILED(hr)) { SetStatus(L"Could not create the output file " + Hex(hr)); return hr; }
            hr = o.writer->AddStream(vt.Get(), &o.vidStream);
            if (SUCCEEDED(hr)) hr = o.writer->SetInputMediaType(o.vidStream, vt.Get(), nullptr);
            if (FAILED(hr)) { SetStatus(L"The file writer rejected the video stream " + Hex(hr)); return hr; }
            if (withAudio) {
                const size_t before = p.tracks.size();
                hr = AddAudioTracks(o.writer.Get(), true);
                if (FAILED(hr)) {   // without audio then (its tracks out again: the writer is dropped)
                    p.tracks.resize(before);
                    o.writer.Reset();
                    continue;
                }
                o.audio = true;
            }
            hr = o.writer->BeginWriting();
            if (FAILED(hr)) { SetStatus(std::wstring(trw(L"El escritor de archivos no pudo iniciarse ", L"The file writer failed to start ")) + Hex(hr)); o.writer.Reset(); return hr; }
        }
        if (!o.writer) return E_FAIL;
        for (auto& e : o.early) {
            if (p.vfr) WriteHeld(o.held, e.Get(), [this, &o](IMFSample* s) { return WriteSideVideo(o, s); });
            else o.writer->WriteSample(o.vidStream, e.Get());
        }
        o.early.clear();
    }
    if (p.vfr) return WriteHeld(o.held, sample, [this, &o](IMFSample* s) { return WriteSideVideo(o, s); });
    return WriteSideVideo(o, sample);
}

HRESULT Recorder::WriteSideVideo(SideOut& o, IMFSample* sample) {
    HRESULT hr = o.writer->WriteSample(o.vidStream, sample);
    if (SUCCEEDED(hr)) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++stats_.framesMuxed;
    }
    return hr;
}

void Recorder::WriteAudioUpTo(uint64_t videoIndex) {
    Pipeline& p = *pipe_;
    if (!p.hasAudio) return;
    // pulled AudioSource::kLatencyFrames late so the sources' jitter buffers are full (no clicks);
    // Stop() writes the last stretch
    const uint64_t at = static_cast<uint64_t>(videoIndex * kAudioRate / p.fps);
    if (at <= AudioSource::kLatencyFrames) return;
    const uint64_t target = at - AudioSource::kLatencyFrames;
    if (target <= p.audioWritten) return;
    WriteAudioFrames(static_cast<size_t>(std::min<uint64_t>(target - p.audioWritten, kAudioRate)));
}

void Recorder::WriteAudioFrames(size_t frames) {
    Pipeline& p = *pipe_;
    if (frames == 0) return;
    bool needSources = false;
    for (const auto& t : p.tracks) needSources |= t.source >= 0;
    if (p.tracks.empty())   // video file not created yet: the layout it will have
        needSources = settings_.audioTracks != AudioTracks::Mix;
    p.mixer.Mix(p.audioFloat, frames, needSources ? &p.perSource : nullptr);

    // tracks of the file, or (before the video file exists) the tracks it is going to get
    std::vector<int> layout;
    if (!p.tracks.empty()) {
        for (const auto& t : p.tracks) layout.push_back(t.source);
    } else {
        if (settings_.audioTracks != AudioTracks::Sources || p.mixer.SourceCount() == 0) layout.push_back(-1);
        if (settings_.audioTracks != AudioTracks::Mix)
            for (size_t i = 0; i < p.mixer.SourceCount(); ++i) layout.push_back(static_cast<int>(i));
    }
    const LONGLONG t = static_cast<LONGLONG>(p.audioWritten) * 10'000'000LL / kAudioRate;
    const LONGLONG d = static_cast<LONGLONG>(frames) * 10'000'000LL / kAudioRate;
    for (size_t ti = 0; ti < layout.size(); ++ti) {
        const int src = layout[ti];
        const std::vector<float>& in = src < 0 ? p.audioFloat : p.perSource[static_cast<size_t>(src)];
        p.audioPcm.resize(in.size());
        for (size_t i = 0; i < in.size(); ++i) p.audioPcm[i] = static_cast<int16_t>(std::lrintf(in[i] * 32767.0f));
        const DWORD bytes = static_cast<DWORD>(p.audioPcm.size() * sizeof(int16_t));
        ComPtr<IMFMediaBuffer> buf;
        ComPtr<IMFSample> smp;
        if (FAILED(MFCreateMemoryBuffer(bytes, &buf))) return;
        BYTE* dst = nullptr;
        buf->Lock(&dst, nullptr, nullptr);
        std::memcpy(dst, p.audioPcm.data(), bytes);
        buf->Unlock();
        buf->SetCurrentLength(bytes);
        MFCreateSample(&smp);
        smp->AddBuffer(buf.Get());
        smp->SetSampleTime(t);
        smp->SetSampleDuration(d);
        if (ti < p.tracks.size()) WriteTrack(p.tracks[ti], smp.Get(), p.channels);
        else p.pendingAudio.emplace_back(ti, smp);
    }
    p.audioWritten += frames;
}

// Copies the NV12/P010 planes of a mapped texture (UV plane follows the Y plane at RowPitch*height).
static void CopyPlanes(uint8_t* dst, UINT dstPitch, const uint8_t* src, UINT srcPitch, UINT rowBytes, UINT height) {
    for (UINT y = 0; y < height; ++y) std::memcpy(dst + (size_t)y * dstPitch, src + (size_t)y * srcPitch, rowBytes);
    const uint8_t* uvSrc = src + (size_t)srcPitch * height;
    uint8_t* uvDst = dst + (size_t)dstPitch * height;
    for (UINT y = 0; y < height / 2; ++y) std::memcpy(uvDst + (size_t)y * dstPitch, uvSrc + (size_t)y * srcPitch, rowBytes);
}

bool Recorder::SubmitFrame(uint64_t index, SideOut* side, LONGLONG at) {
    Pipeline& p = *pipe_;
    const double fps = side ? side->fps : p.fps;
    std::vector<PoolSurface>& pool = side ? side->pool : p.pool;
    VideoEncoder& enc = side ? side->enc : p.enc;
    const LONGLONG t = at >= 0 ? at : static_cast<LONGLONG>(index * 10'000'000 / fps);
    const LONGLONG dur = static_cast<LONGLONG>(10'000'000 / fps);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = p.ivIn.Get();
    ComPtr<IMFSample> smp;
    ComPtr<IMFMediaBuffer> buf;

    // Encoder input surface (zero-copy and cross-adapter): reuse one nobody holds any more.
    auto acquireSurface = [&](ID3D11Device* dev, bool withView) -> PoolSurface* {
        for (auto& s : pool)
            if (RefCount(s.tex.Get()) == s.idleRefs) return &s;
        if (pool.size() >= kMaxPool) return nullptr;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = p.outW;
        td.Height = p.outH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = p.tenBit ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        td.SampleDesc = {1, 0};
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_VIDEO_ENCODER;
        PoolSurface s;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &s.tex))) {
            td.BindFlags = D3D11_BIND_RENDER_TARGET;   // some drivers reject VIDEO_ENCODER on NV12 RTs
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &s.tex))) return nullptr;
        }
        if (withView) {
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
            ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            if (FAILED(p.vdev->CreateVideoProcessorOutputView(s.tex.Get(), p.venum.Get(), &ovd, &s.view))) return nullptr;
        }
        s.idleRefs = RefCount(s.tex.Get());
        pool.push_back(std::move(s));
        return &pool.back();
    };

    if (p.path == FeedPath::ZeroCopy) {
        PoolSurface* surf = acquireSurface(p.dev.Get(), true);
        if (!surf) return false;   // encoder still holds every surface: drop this slot
        if (p.yuvShader) { if (!p.yuv.Write(p.ctx.Get(), surf->tex.Get())) return false; }
        else p.vctx->VideoProcessorBlt(p.vp.Get(), surf->view.Get(), 0, 1, &stream);
        MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), surf->tex.Get(), 0, FALSE, &buf);
    } else {
        if (p.yuvShader) { if (!p.yuv.Write(p.ctx.Get(), p.convTarget.Get())) return false; }
        else p.vctx->VideoProcessorBlt(p.vp.Get(), p.convView.Get(), 0, 1, &stream);
        p.ctx->CopyResource(p.staging.Get(), p.convTarget.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(p.ctx->Map(p.staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        const UINT rowBytes = p.outW * (p.tenBit ? 2 : 1);
        if (p.path == FeedPath::CrossAdapter) {
            PoolSurface* surf = acquireSurface(p.encDev.Get(), false);
            D3D11_MAPPED_SUBRESOURCE u{};
            if (!surf || FAILED(p.encCtx->Map(p.upload.Get(), 0, D3D11_MAP_WRITE, 0, &u))) {
                p.ctx->Unmap(p.staging.Get(), 0);
                return false;
            }
            CopyPlanes(static_cast<uint8_t*>(u.pData), u.RowPitch, static_cast<const uint8_t*>(m.pData), m.RowPitch, rowBytes, p.outH);
            p.encCtx->Unmap(p.upload.Get(), 0);
            p.ctx->Unmap(p.staging.Get(), 0);
            p.encCtx->CopyResource(surf->tex.Get(), p.upload.Get());
            MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), surf->tex.Get(), 0, FALSE, &buf);
        } else {
            const DWORD total = rowBytes * p.outH * 3 / 2;
            MFCreateMemoryBuffer(total, &buf);
            BYTE* dst = nullptr;
            buf->Lock(&dst, nullptr, nullptr);
            CopyPlanes(dst, rowBytes, static_cast<const uint8_t*>(m.pData), m.RowPitch, rowBytes, p.outH);
            buf->Unlock();
            buf->SetCurrentLength(total);
            p.ctx->Unmap(p.staging.Get(), 0);
        }
    }
    if (!buf) return false;
    MFCreateSample(&smp);
    smp->AddBuffer(buf.Get());
    smp->SetSampleTime(t);
    smp->SetSampleDuration(dur);
    bool& vfrFirst = side ? side->vfrFirst : p.vfrFirst;
    if (at >= 0 ? vfrFirst : index == 0) smp->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
    if (at >= 0) vfrFirst = false;
    HRESULT hr = enc.Encode(smp.Get());
    if (hr == MF_E_NOTACCEPTING) return false;   // encoder busy for a moment: this frame is dropped, recording goes on
    if (FAILED(hr)) {
        const std::wstring which = side ? L" (" + FromUtf8(RateText(side->fps)) + L" fps output)"
                                        : p.cmpOn && p.cmp.Layout() == CompareLayout::Files ? L" (" + FromUtf8(RateText(p.fps)) + L" fps output)"
                                                                                           : std::wstring();
        SetStatus(hr == MF_E_TRANSFORM_ASYNC_LOCKED
                      ? std::wstring(trw(L"El codificador dejó de responder durante 10 s", L"The encoder stopped responding for 10 s")) + which +
                            trw(L"; grabación detenida", L"; recording stopped")
                      : std::wstring(trw(L"Error del codificador ", L"Encoder error ")) + Hex(hr) + which);
        stop_ = true;
        return false;
    }
    return true;
}

void Recorder::Worker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Pipeline& p = *pipe_;
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq);
    const double ticksPerFrame = static_cast<double>(freq.QuadPart) / p.fps;
    QueryPerformanceCounter(&now);
    double nextTick = static_cast<double>(now.QuadPart);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    uint64_t timeline = 0;     // frame slots of recorded (unpaused) time
    double prevTakeAt = 0;     // display-locked: when the previous frame was taken
    double vbCarry = 0;        // display-locked: fraction of a refresh interval carried to the next frame
    const HANDLE gameEvent = p.capture->FrameEvent();   // game capture: paced on the game's Presents
    double gamePhase = 0;      // game capture: offset of the slot grid towards the Presents (QPC ticks)
    // variable frame rate (QPC ticks): recorded time = QPC - vfrStart - vfrPaused
    const double vfrStart = nextTick;
    double vfrPaused = 0, vfrPauseAt = 0, vfrLastTake = 0;
    LONGLONG vfrLastStamp = -1;
    // MMCSS: the scheduler favours this thread like a capture / pro-audio thread
    DWORD mmIndex = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Capture", &mmIndex);
    if (mm) AvSetMmThreadPriority(mm, AVRT_PRIORITY_HIGH);

    while (!stop_) {
        // When to take this slot's frame: its own time, or (locked to the display) 60 % into the
        // refresh interval that time falls in, where the newest frame is settled: then a recording
        // at 1/2, 1/3 ... of the refresh rate takes exactly every 2nd, 3rd ... frame shown.
        double takeAt = nextTick;
        double vbLast = 0, vbPeriod = 0;
        if (p.vfr) {
            // Variable frame rate: no slot grid. The next frame is the next new image (a Present of the game,
            // or a new capture frame polled at the maximum rate), never sooner than about one frame at the
            // maximum rate after the previous one. With nothing new for a second the image repeats (players
            // and seeking want a frame now and then).
            auto waitUntil = [&](double when) {
                QueryPerformanceCounter(&now);
                const double ms = (when - static_cast<double>(now.QuadPart)) * 1000.0 / freq.QuadPart;
                if (ms <= 0) return;
                if (timer && ms > 1.0) {
                    LARGE_INTEGER due;
                    due.QuadPart = -static_cast<LONGLONG>((ms - 0.5) * 10000.0);
                    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject(timer, 1000);
                }
                do { QueryPerformanceCounter(&now); } while (static_cast<double>(now.QuadPart) < when);
            };
            // Game capture, first frame: the next Present, so the file does not begin with an image presented
            // before it and then the next one a moment later.
            if (gameEvent && vfrLastTake <= 0) {
                ResetEvent(gameEvent);
                WaitForSingleObject(gameEvent, paused_ ? 50 : 1000);
            }
            if (vfrLastTake > 0) {
                // paused: look again every 50 ms (resuming is noticed quickly even when the game does not present)
                const double keepAlive = vfrLastTake + (paused_ ? 0.05 : 1.0) * static_cast<double>(freq.QuadPart);
                if (gameEvent) {
                    while (!stop_) {
                        QueryPerformanceCounter(&now);
                        const double t = static_cast<double>(now.QuadPart);
                        if (t >= keepAlive) break;
                        const DWORD ms = static_cast<DWORD>(std::ceil((keepAlive - t) * 1000.0 / freq.QuadPart));
                        if (WaitForSingleObject(gameEvent, std::max<DWORD>(1, ms)) == WAIT_OBJECT_0) break;
                    }
                } else {
                    waitUntil(std::min(nextTick, keepAlive));
                }
                waitUntil(vfrLastTake + 0.8 * ticksPerFrame);
            }
            QueryPerformanceCounter(&now);
            takeAt = static_cast<double>(now.QuadPart);
        } else {
        if (p.vblank && p.vblank->Get(vbLast, vbPeriod)) {
            constexpr double ph = 0.6;
            // Snap a time to "60 % into its refresh interval".
            auto snap = [&](double t) { return vbLast + (std::round((t - vbLast) / vbPeriod - ph) + ph) * vbPeriod; };
            if (prevTakeAt <= 0 || std::fabs(prevTakeAt - nextTick) > ticksPerFrame + 2 * vbPeriod) {
                // (re)start: the interval this slot falls in
                takeAt = vbLast + (std::floor((nextTick - vbLast) / vbPeriod) + ph) * vbPeriod;
                vbCarry = 0.5;
            } else {
                // Advance a whole number of refreshes from the previous frame (the fraction carried over,
                // like a line drawing algorithm) instead of placing every slot on its own: a slot that
                // falls right at a vblank would otherwise flip between two intervals with timing noise
                // (2, 4, 2 ... refreshes apart instead of 3, 3, 3).
                // A ratio within 1 % of a whole number (180 Hz / 60 fps = 3) is that number exactly: the
                // measured period wobbles a little, and a carry hovering at a whole number would
                // turn 4, 4, 4 into 3, 5, 4 ...
                const double ratio = ticksPerFrame / vbPeriod;
                double steps;
                if (std::fabs(ratio - std::round(ratio)) < 0.01) {
                    steps = std::max(1.0, std::round(ratio));
                    vbCarry = 0.5;
                } else {
                    vbCarry += ratio;
                    steps = std::max(1.0, std::floor(vbCarry));
                    vbCarry -= steps;
                }
                // stay with the wall clock: correct only when a whole interval away (refresh rate and fps
                // are never exact multiples)
                const double candidate = prevTakeAt + steps * vbPeriod;
                if (candidate < nextTick - 1.4 * vbPeriod) ++steps;
                else if (candidate > nextTick + 1.6 * vbPeriod && steps > 1) --steps;
                takeAt = snap(prevTakeAt + steps * vbPeriod);
            }
        }
        prevTakeAt = takeAt;
        double waitTicks = 0;
        if (gameEvent) {
            // Game capture: the slot takes the first Present that arrives within half a slot of its
            // time (one image per Present when the game runs at the recording rate), or the newest one
            // when the window closes (game slower: the frame repeats). The slot grid follows the game's
            // phase (bounded, so the recording keeps wall-clock time): Presents never sit at a slot
            // boundary, where timing noise would alternate doubled and dropped frames.
            const double target = nextTick + gamePhase;
            const double open = target - 0.5 * ticksPerFrame, close = target + 0.5 * ticksPerFrame;
            double arrival = 0;
            while (!stop_) {
                QueryPerformanceCounter(&now);
                const double t = static_cast<double>(now.QuadPart);
                if (t >= close) break;
                const DWORD ms = static_cast<DWORD>(std::ceil((close - t) * 1000.0 / freq.QuadPart));
                if (WaitForSingleObject(gameEvent, std::max<DWORD>(1, ms)) == WAIT_OBJECT_0) {
                    QueryPerformanceCounter(&now);
                    if (static_cast<double>(now.QuadPart) >= open) { arrival = static_cast<double>(now.QuadPart); break; }
                }
            }
            if (arrival > 0)
                gamePhase = std::clamp(gamePhase + 0.1 * (arrival - target), -0.45 * ticksPerFrame, 0.45 * ticksPerFrame);
            takeAt = arrival > 0 ? arrival : close;
            prevTakeAt = takeAt;
        } else {
            // Sleep until then (high-resolution waitable timer, then a short spin).
            QueryPerformanceCounter(&now);
            waitTicks = takeAt - static_cast<double>(now.QuadPart);
        }
        if (waitTicks > 0) {
            const double waitMs = waitTicks * 1000.0 / freq.QuadPart;
            if (timer && waitMs > 1.0) {
                LARGE_INTEGER due;
                due.QuadPart = -static_cast<LONGLONG>((waitMs - 0.5) * 10000.0);
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, 1000);
            }
            do { QueryPerformanceCounter(&now); } while (static_cast<double>(now.QuadPart) < takeAt);
        }
        }   // fixed frame rate
        if (stop_) break;

        bool lost = false;
        const bool changed = p.capture->Acquire(lost);
        if (telemetry_) telemetry_->PushCaptureFrames(p.capture->TakeFrameTimes());
        if (lost) {
            const std::wstring why = p.capture->LostReason();
            SetStatus(!why.empty()    ? why + trw(L" Grabación detenida y guardada.", L" Recording stopped and saved.")
                      : p.windowMode ? L"The recorded window was closed. Recording stopped and saved."
                                     : L"Display capture lost (display mode change, UAC or secure desktop). Recording stopped and saved.");
            break;
        }

        if (p.vfr) {
            if (paused_) {
                if (vfrPauseAt <= 0) vfrPauseAt = takeAt;
                vfrLastTake = takeAt;
            } else if (vfrPauseAt > 0) {
                vfrPaused += takeAt - vfrPauseAt;
                vfrPauseAt = 0;
                vfrLastTake = 0;   // the first frame after a pause is taken right away
            }
        }
        if (paused_) {
            p.mixer.Clear();
            nextTick += ticksPerFrame;
            QueryPerformanceCounter(&now);
            if (static_cast<double>(now.QuadPart) > nextTick) nextTick = static_cast<double>(now.QuadPart);
            continue;
        }

        // Variable frame rate: nothing new (the game did not present, the capture has no new image) and not a
        // second since the last frame: no frame. Otherwise stamped with when the image was presented.
        LONGLONG vfrStamp = -1;
        uint32_t vfrDue = 0;   // comparison: the outputs that take this image
        if (p.vfr) {
            nextTick = takeAt + ticksPerFrame;   // polled captures: next look
            const bool repeat = vfrLastTake > 0 && takeAt >= vfrLastTake + static_cast<double>(freq.QuadPart);
            if (!changed && vfrLastTake > 0 && !repeat) continue;
            double shown = takeAt;
            if (changed) {
                const double presented = static_cast<double>(p.capture->LatestTime()) * freq.QuadPart / 10'000'000.0;
                // Windows.Graphics.Capture stamps a frame with the composition it belongs to, a moment ahead
                if (presented > takeAt - 0.25 * freq.QuadPart && presented < takeAt + 0.05 * freq.QuadPart) shown = presented;
            }
            const double rec = std::max(0.0, shown - vfrStart - vfrPaused);
            vfrStamp = std::llround(rec * 10'000'000.0 / freq.QuadPart);
            if (vfrStamp <= vfrLastStamp) vfrStamp = vfrLastStamp + 1000;   // strictly increasing (0.1 ms)
            if (p.cmpOn) {
                // each output on its own clock: an image only for those whose next frame is due (all of
                // them for the once-a-second repeat); none due: this Present is not recorded
                vfrDue = changed ? p.cmp.DueAt(vfrStamp) : (1u << p.cmp.Count()) - 1;
                if (!vfrDue) continue;
                p.cmp.Took(vfrDue, vfrStamp);
            }
            vfrLastTake = takeAt;
            vfrLastStamp = vfrStamp;
            timeline = static_cast<uint64_t>(vfrStamp * p.fps / 10'000'000LL);   // audio and the time shown follow it
        }

        // Late by whole slots (slow encoder, system hitch): skip them so video and audio keep wall-clock time.
        QueryPerformanceCounter(&now);
        const double late = (static_cast<double>(now.QuadPart) - takeAt) / ticksPerFrame;
        if (!p.vfr && late >= 1.0) {
            const uint64_t skip = static_cast<uint64_t>(late);
            timeline += skip;
            nextTick += skip * ticksPerFrame;
            std::lock_guard<std::mutex> lock(mutex_);
            stats_.framesDropped += skip;
        }

        LARGE_INTEGER t0;
        QueryPerformanceCounter(&t0);
        WriteAudioUpTo(timeline);
        const int64_t take100ns = static_cast<int64_t>(takeAt * 10'000'000.0 / freq.QuadPart);
        bool ok = true;
        if (p.cmpOn && p.cmp.Layout() == CompareLayout::Files) {
            // Every output whose turn it is: decorated with its own metrics, into its own encoder.
            const uint32_t due = p.vfr ? vfrDue : p.cmp.Due(timeline);
            for (uint32_t i = 0; i < p.cmp.Count(); ++i) {
                if (!(due & (1u << i))) continue;
                p.cmp.Record(i, take100ns);
                ID3D11Texture2D* frame = p.latest;
                Decorate(frame, static_cast<int>(i));
                if (i == p.mainOut && shotRequested_.exchange(false)) SaveScreenshot(frame);
                if (p.convOn) p.conv.Convert(p.ctx.Get(), frame);
                if (i == p.mainOut) {
                    ok = SubmitFrame(timeline, nullptr, vfrStamp);
                } else {
                    for (auto& o : p.sides)
                        if (o->output == i && !SubmitFrame(p.vfr ? 0 : p.cmp.OutputIndex(i, timeline), o.get(), vfrStamp)) {
                            std::lock_guard<std::mutex> lock(mutex_);
                            ++stats_.framesDropped;
                        }
                }
                if (stop_) break;
            }
        } else {
            ID3D11Texture2D* frame = p.latest;
            if (p.cmpOn) frame = p.vfr ? p.cmp.ComposeMask(p.ctx.Get(), frame, vfrDue, take100ns) : p.cmp.Compose(p.ctx.Get(), frame, timeline, take100ns);
            Decorate(frame);
            if (shotRequested_.exchange(false)) SaveScreenshot(frame);
            if (p.convOn) p.conv.Convert(p.ctx.Get(), frame);
            ok = SubmitFrame(timeline, nullptr, vfrStamp);
        }
        LARGE_INTEGER t1;
        QueryPerformanceCounter(&t1);
        const double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (ok) {
                ++stats_.framesEncoded;
                p.sumFrameMs += ms;
                stats_.avgFrameMs = p.sumFrameMs / stats_.framesEncoded;
                stats_.maxFrameMs = std::max(stats_.maxFrameMs, ms);
            } else {
                ++stats_.framesDropped;
            }
            stats_.seconds = static_cast<double>(timeline + 1) / p.fps;
            stats_.syncedHz = vbPeriod > 0 ? static_cast<double>(freq.QuadPart) / vbPeriod : 0;
        }
        if (!p.vfr) {
            ++timeline;
            nextTick += ticksPerFrame;
        }
    }
    if (timer) CloseHandle(timer);
    if (mm) AvRevertMmThreadCharacteristics(mm);
    running_ = false;
    CoUninitialize();
}

// Draws the pointer, the metrics panel and the keys panel on a copy of the captured image.
void Recorder::Decorate(ID3D11Texture2D*& frame, int output) {
    Pipeline& p = *pipe_;
    if (!p.decorReady) return;
    if (liveVersion_ != p.lookVersion) {
        std::lock_guard<std::mutex> lock(liveMutex_);
        p.look = live_;
        p.lookVersion = liveVersion_;
    }
    const Settings& L = p.look;
    const bool metrics = L.overlayVideo && telemetry_;
    const bool keys = L.input.video && (L.input.keys || L.input.mouse);
    // the pointer is drawn where it is on screen: right on comparison strips, not in scaled grid cells
    const bool pointer = L.cursor != CursorMode::Hide;
    const bool clicks = L.cursor == CursorMode::Highlight || L.cursor == CursorMode::ClicksOnly;
    if ((keys || clicks) && !p.inputHeld) {
        InputMonitor::Acquire();
        p.inputHeld = true;
    }
    p.ctx->CopyResource(p.composite.Get(), frame);   // the capture, or the comparison composed from it
    frame = p.composite.Get();
    if (!metrics && !keys && !pointer) return;
    if (!p.decor.Begin(p.composite.Get())) return;
    if (metrics) {
        p.overlayData = telemetry_->Snapshot();   // every frame: the graph scrolls smoothly
        if (p.cmpOn) {   // comparison: a panel per output (per file) with that output's own frame times
            LARGE_INTEGER now, freq;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&freq);
            const int64_t t = static_cast<int64_t>(static_cast<double>(now.QuadPart) * 10'000'000.0 / freq.QuadPart);
            for (uint32_t i = 0; i < p.cmp.Count(); ++i) {
                if (output >= 0 && static_cast<int>(i) != output) continue;
                OverlayData d = p.overlayData;
                d.frames = p.cmp.Metrics(i, t);
                const RECT area = p.cmp.Area(i);
                DrawMetricsPanel(p.decor, p.ovPainter, d, L.ov, &area);
            }
        } else {
            DrawMetricsPanel(p.decor, p.ovPainter, p.overlayData, L.ov);
        }
    }
    InputSnapshot in;
    if (p.inputHeld) in = InputMonitor::Snapshot(L.input.combosOnly, L.input.fadeMs);
    if (keys) DrawInputPanel(p.decor, p.inputText, in, L.input, L.ov);
    if (pointer) {
        POINT origin = p.origin;
        if (p.windowMode && p.windowHwnd) {
            RECT wr{};
            if (FAILED(DwmGetWindowAttribute(p.windowHwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) GetWindowRect(p.windowHwnd, &wr);
            origin = POINT{wr.left, wr.top};
        }
        if (p.cmpOn && p.cmp.Layout() == CompareLayout::Grid) {   // in every cell of the full-size grid
            for (uint32_t i = 0; i < p.cmp.Count(); ++i) {
                const RECT a = p.cmp.Area(i);
                p.cursor.Draw(p.decor, POINT{origin.x - a.left, origin.y - a.top}, L.cursor, L.clickEffect, p.inputHeld ? &in : nullptr);
            }
        } else {
            p.cursor.Draw(p.decor, origin, L.cursor, L.clickEffect, p.inputHeld ? &in : nullptr);
        }
    }
    p.decor.End();
}

// Reads the frame back and saves it on another thread so the recording keeps its pace.
void Recorder::SaveScreenshot(ID3D11Texture2D* frame) {
    Pipeline& p = *pipe_;
    D3D11_TEXTURE2D_DESC td{};
    frame->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(p.dev->CreateTexture2D(&td, nullptr, &staging))) return;
    p.ctx->CopyResource(staging.Get(), frame);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(p.ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
    auto img = std::make_shared<FrameImage>();
    img->width = td.Width;
    img->height = td.Height;
    img->fp16 = td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const size_t row = static_cast<size_t>(td.Width) * (img->fp16 ? 8 : 4);
    img->pixels.resize(row * td.Height);
    for (UINT y = 0; y < td.Height; ++y)
        std::memcpy(img->pixels.data() + y * row, static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch, row);
    p.ctx->Unmap(staging.Get(), 0);
    if (img->fp16) {
        const auto displays = ListDisplays();
        const uint32_t idx = p.windowMode && p.windowHwnd ? DisplayIndexForWindow(p.windowHwnd) : settings_.monitorIndex;
        if (idx < displays.size()) img->sdrWhiteNits = SdrWhiteNits(displays[idx].name);
    }
    const std::wstring path = ScreenshotPath(settings_);
    const bool png = settings_.screenshotPng;
    std::thread([this, img, path, png] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::wstring err;
        const bool ok = SaveFrameImage(*img, path, png, err);
        CoUninitialize();
        std::lock_guard<std::mutex> lock(mutex_);
        shotResult_ = ok ? path : L"!" + err;
    }).detach();
}

// Worker thread: converts each MP4 the recording wrote to its final file, and deletes the MP4 after a
// successful conversion (a failed one stays on disk, so nothing is lost).
void Recorder::ConvertJobs(std::vector<std::pair<std::wstring, std::wstring>> jobs, Settings fs) {
    const uint32_t kbps = fs.audioCodec == AudioCodec::AC3 ? (fs.ac3BitrateKbps ? fs.ac3BitrateKbps : 448) : fs.aacBitrateKbps;
    std::wstring done, failed, error;
    for (const auto& j : jobs) {
        std::wstring err;
        if (ConvertWithFfmpeg(j.first, j.second, fs.container, fs.codec, fs.audioCodec, kbps, fs.faststart, err)) {
            DeleteFileW(j.first.c_str());
            done += (done.empty() ? L"" : L", ") + j.second;
        } else {
            failed += (failed.empty() ? L"" : L", ") + j.first;
            error = err;
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (failed.empty()) status_ = std::wstring(trw(L"Guardado: ", L"Saved: ")) + done;
    else status_ = trw(L"No se pudo convertir (queda el MP4): ", L"Could not convert (the MP4 is kept): ") + failed + L"  |  " + error;
}

void Recorder::Stop() {
    if (!pipe_) return;
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    Pipeline& p = *pipe_;
    // the audio still held back by the sources' jitter buffers
    if ((p.audioOnly || p.hasAudio) && !paused_ && p.audioWritten > 0) WriteAudioFrames(AudioSource::kLatencyFrames);
    HRESULT hr = p.audioOnly ? S_OK : p.enc.Drain();
    if (FAILED(hr)) SetStatus(std::wstring(trw(L"Falló el vaciado del codificador ", L"Encoder drain failed ")) + Hex(hr));
    if (p.heldVideo) WriteHeld(p.heldVideo, nullptr, [this](IMFSample* s) { return WriteMainVideo(s); });
    for (auto& o : p.sides) {
        if (FAILED(o->enc.Drain())) SetStatus(std::wstring(trw(L"Falló el vaciado del codificador (", L"Encoder drain failed (")) + o->file + L")");
        SideOut& so = *o;
        if (so.held && so.writer) WriteHeld(so.held, nullptr, [this, &so](IMFSample* s) { return WriteSideVideo(so, s); });
    }
    p.mixer.Stop();
    // AC-3 tracks: flush the encoder's last frames before the files are closed.
    for (auto& t : p.tracks)
        if (t.ac3) {
            if (!t.ac3->Finish(t.ac3Bytes) || FAILED(EmitAc3(t))) SetStatus(trw(L"AC-3: no se pudieron escribir los últimos fotogramas", L"AC-3: could not write the last frames"));
            t.raw.reset();
        }
    if (p.inputHeld) {
        InputMonitor::Release();
        p.inputHeld = false;
    }
    if (p.audioOnly) {
        HRESULT fin = S_OK;
        for (auto& w : p.audioWriters)
            if (FAILED(hr = w->Finalize())) fin = hr;
        std::wstring files;
        for (const auto& f : p.audioFiles) files += (files.empty() ? L"" : L", ") + f;
        std::lock_guard<std::mutex> lock(mutex_);
        if (FAILED(fin)) status_ = std::wstring(trw(L"Falló la finalización ", L"Finalize failed ")) + Hex(fin);
        else if (IsRecordingStatus(status_) || status_.empty()) status_ = std::wstring(trw(L"Guardado: ", L"Saved: ")) + files;
        else status_ += std::wstring(L"  |  ") + trw(L"Guardado: ", L"Saved: ") + files;
    } else if (p.writer) {
        hr = p.writer->Finalize();
        // comparison in separate files: every file, in output order
        std::vector<std::pair<uint32_t, std::wstring>> saved{{p.mainOut, file_}};
        for (auto& o : p.sides) {
            if (!o->writer) continue;
            const HRESULT h = o->writer->Finalize();
            if (FAILED(h)) hr = h;
            else saved.push_back({o->output, o->file});
            o->writer.Reset();
        }
        std::sort(saved.begin(), saved.end());
        if (NeedsFfmpeg(finalSettings_) && SUCCEEDED(hr)) {
            // Convert in the background: WebM re-encodes the video, which takes a while.
            std::vector<std::pair<std::wstring, std::wstring>> jobs;   // (the MP4 written, the final file)
            for (const auto& f : saved) jobs.push_back({f.second, ConvertedName(f.second, finalSettings_.container)});
            {
                std::lock_guard<std::mutex> lock(mutex_);
                status_ = trw(L"Convirtiendo con ffmpeg…", L"Converting with ffmpeg…");
            }
            convert_ = std::thread([this, jobs] { ConvertJobs(jobs, finalSettings_); });
        } else {
        std::wstring files;
        for (const auto& f : saved) files += (files.empty() ? L"" : L", ") + f.second;
        std::lock_guard<std::mutex> lock(mutex_);
        if (FAILED(hr)) status_ = std::wstring(trw(L"Falló la finalización ", L"Finalize failed ")) + Hex(hr);
        else if (IsRecordingStatus(status_) || status_.empty()) status_ = std::wstring(trw(L"Guardado: ", L"Saved: ")) + files;
        else status_ += std::wstring(L"  |  ") + trw(L"Guardado: ", L"Saved: ") + files;
        }
    } else {
        std::lock_guard<std::mutex> lock(mutex_);
        if (IsRecordingStatus(status_)) status_ = trw(L"No se codificó nada; no se escribió ningún archivo", L"Nothing was encoded; no file written");
    }
    p.writer.Reset();
    p.enc.Close();
    for (auto& o : p.sides) o->enc.Close();
    pipe_.reset();
    running_ = false;
    paused_ = false;
    captureHwnd_ = nullptr;
    if (telemetry_) telemetry_->SetTarget(0);
}
