#include "i18n.h"
#include "benchmark.h"

#include "video_encoder.h"

#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <mfapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace {

using Clock = std::chrono::steady_clock;

FILE* OpenFile(const std::wstring& path, const wchar_t* mode) {
    FILE* f = nullptr;
    return _wfopen_s(&f, path.c_str(), mode) == 0 ? f : nullptr;
}

double Since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

// Diagnostics: OPENREC_BENCH_LOG=<file> appends every benchmark step to that file.
void Trace(const std::wstring& line) {
    wchar_t path[MAX_PATH];
    if (!GetEnvironmentVariableW(L"OPENREC_BENCH_LOG", path, MAX_PATH)) return;
    if (FILE* f = OpenFile(path, L"a, ccs=UTF-8")) {
        fwprintf(f, L"%ls\n", line.c_str());
        fclose(f);
    }
}

// Synthetic NV12 frame: gradients, moving bars and fine noise, so encoders do real work.
void FillNv12(uint8_t* y, size_t yPitch, uint8_t* uv, size_t uvPitch, uint32_t w, uint32_t h, int frame) {
    uint32_t seed = 0x9E3779B9u * (frame + 1);
    for (uint32_t r = 0; r < h; ++r) {
        uint8_t* row = y + r * yPitch;
        for (uint32_t c = 0; c < w; ++c) {
            seed = seed * 1664525u + 1013904223u;
            const int bars = ((c + frame * 24) / 64) & 1 ? 40 : 0;
            const int v = static_cast<int>((c * 160) / w + (r * 60) / h) + bars + static_cast<int>(seed >> 28);
            row[c] = static_cast<uint8_t>(std::clamp(v + 16, 16, 235));
        }
    }
    for (uint32_t r = 0; r < h / 2; ++r) {
        uint8_t* row = uv + r * uvPitch;
        for (uint32_t c = 0; c < w / 2; ++c) {
            row[c * 2] = static_cast<uint8_t>(96 + (c * 64) / (w / 2));
            row[c * 2 + 1] = static_cast<uint8_t>(160 - (r * 64) / (h / 2) + ((frame * 4) & 15));
        }
    }
}

constexpr int kVariants = 4;    // distinct pictures
constexpr int kPool = 16;       // distinct GPU surfaces, so no two in-flight frames share one (like the recorder's pool)

// Every frame handed to the encoder owns its surface / buffer: encoders (the software ones run
// several threads) may still read a frame after Encode() returned.
struct FrameSource {
    std::vector<ComPtr<ID3D11Texture2D>> tex;            // GPU path: kPool surfaces
    std::vector<std::vector<uint8_t>> mem;               // system-memory path: picture templates
    DWORD memBytes = 0;

    bool Init(ID3D11Device* dev, uint32_t w, uint32_t h) {
        if (dev) {
            ComPtr<ID3D11DeviceContext> ctx;
            dev->GetImmediateContext(&ctx);
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w;
            td.Height = h;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_NV12;
            td.SampleDesc = {1, 0};
            td.Usage = D3D11_USAGE_STAGING;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            ComPtr<ID3D11Texture2D> staging;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) return false;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.CPUAccessFlags = 0;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_VIDEO_ENCODER;
            for (int i = 0; i < kPool; ++i) {
                ComPtr<ID3D11Texture2D> t;
                if (FAILED(dev->CreateTexture2D(&td, nullptr, &t))) {
                    td.BindFlags = D3D11_BIND_RENDER_TARGET;   // same fallback as the recorder
                    if (FAILED(dev->CreateTexture2D(&td, nullptr, &t))) return false;
                }
                D3D11_MAPPED_SUBRESOURCE m;
                if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_WRITE, 0, &m))) return false;
                auto* base = static_cast<uint8_t*>(m.pData);
                FillNv12(base, m.RowPitch, base + static_cast<size_t>(m.RowPitch) * h, m.RowPitch, w, h, i % kVariants);
                ctx->Unmap(staging.Get(), 0);
                ctx->CopyResource(t.Get(), staging.Get());
                tex.push_back(t);
            }
            ctx->Flush();
            return true;
        }
        memBytes = w * h * 3 / 2;
        for (int i = 0; i < kVariants; ++i) {
            std::vector<uint8_t> p(memBytes);
            FillNv12(p.data(), w, p.data() + static_cast<size_t>(w) * h, w, w, h, i);
            mem.push_back(std::move(p));
        }
        return true;
    }

    ComPtr<IMFSample> Make(int i, LONGLONG t, LONGLONG d) {
        ComPtr<IMFMediaBuffer> buf;
        if (!tex.empty()) {
            MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), tex[i % tex.size()].Get(), 0, FALSE, &buf);
        } else if (SUCCEEDED(MFCreateMemoryBuffer(memBytes, &buf))) {   // fresh buffer per frame
            BYTE* p = nullptr;
            if (SUCCEEDED(buf->Lock(&p, nullptr, nullptr))) {
                memcpy(p, mem[i % mem.size()].data(), memBytes);
                buf->Unlock();
                buf->SetCurrentLength(memBytes);
            }
        }
        ComPtr<IMFSample> s;
        if (!buf || FAILED(MFCreateSample(&s))) return nullptr;
        s->AddBuffer(buf.Get());
        s->SetSampleTime(t);
        s->SetSampleDuration(d);
        return s;
    }
};

uint32_t Even(double v) { return std::max<uint32_t>(2, static_cast<uint32_t>(std::lround(v / 2)) * 2); }

// Encodes up to `frames` frames (or for `budget` seconds) and returns the sustained fps.
double TimeEncoder(const EncoderInfo& e, ID3D11Device* dev, uint32_t w, uint32_t h, int frames, double budget, std::wstring& err) {
    EncoderConfig cfg;
    cfg.codec = e.codec;
    cfg.width = w;
    cfg.height = h;
    cfg.fps = 60;
    cfg.rateControl = RateControl::VBR;
    cfg.bitrateKbps = std::clamp<uint32_t>(static_cast<uint32_t>(w * h * 60.0 * 0.1 / 1000), 4000, 100000);
    Trace(L"open " + e.friendlyName + L" " + std::to_wstring(w) + L"x" + std::to_wstring(h));
    VideoEncoder enc;
    if (!enc.Open(static_cast<IMFActivate*>(e.activate), dev, cfg, err)) return 0;
    Trace(std::wstring(L"  opened d3d=") + (enc.UsesD3D() ? L"1" : L"0") + L" async=" + (enc.IsAsync() ? L"1" : L"0"));
    // The 32-bit NVIDIA MFT occasionally crashed when fed right after it started streaming; a
    // recording always has its capture set-up in between, the benchmark gets an explicit pause.
    if (enc.IsAsync()) Sleep(100);
    FrameSource src;
    if (!src.Init(enc.UsesD3D() ? dev : nullptr, w, h)) {
        err = L"benchmark frames";
        return 0;
    }
    Trace(L"  frames ready");
    int out = 0;
    enc.onOutput = [&](IMFSample*) {
        ++out;
        return S_OK;
    };
    const LONGLONG dur = 10'000'000 / 60;
    // Warm-up: the first frames include driver start-up.
    for (int i = 0; i < 8; ++i)
        if (auto s = src.Make(i, i * dur, dur); !s || FAILED(enc.Encode(s.Get()))) { err = L"Encode"; return 0; }
    const auto t0 = Clock::now();
    int sent = 0;
    for (; sent < frames && Since(t0) < budget; ++sent) {
        auto s = src.Make(sent, (sent + 8) * dur, dur);
        if (!s || FAILED(enc.Encode(s.Get()))) { err = L"Encode"; return 0; }
    }
    Trace(L"  encoded " + std::to_wstring(sent) + L", draining");
    if (FAILED(enc.Drain())) { err = L"Drain"; return 0; }
    const double secs = Since(t0);
    Trace(L"  drained out=" + std::to_wstring(out));
    if (out < (sent + 8) * 9 / 10) {   // an encoder that silently drops frames is not "fast"
        err = L"output " + std::to_wstring(out) + L"/" + std::to_wstring(sent + 8);
        return 0;
    }
    return secs > 0 ? sent / secs : 0;
}

// One thread mixing 3 stereo float sources with gain and peak metering (what the audio mixer does).
double MixThroughput() {
    constexpr size_t kFrames = 4800, kCh = 2, kSrc = 3;
    std::vector<float> in(kFrames * kCh * kSrc), out(kFrames * kCh);
    for (size_t i = 0; i < in.size(); ++i) in[i] = std::sin(static_cast<float>(i) * 0.01f) * 0.5f;
    const float gains[kSrc] = {1.0f, 0.7f, 1.2f};
    volatile float sink = 0;
    size_t samples = 0;
    const auto t0 = Clock::now();
    while (Since(t0) < 0.15) {
        std::fill(out.begin(), out.end(), 0.0f);
        for (size_t s = 0; s < kSrc; ++s) {
            const float* src = in.data() + s * kFrames * kCh;
            const float g = gains[s];
            for (size_t i = 0; i < kFrames * kCh; ++i) out[i] += src[i] * g;
        }
        float peak = 0;
        for (size_t i = 0; i < kFrames * kCh; ++i) {
            const float v = std::clamp(out[i], -1.0f, 1.0f);
            out[i] = v;
            peak = std::max(peak, std::fabs(v));
        }
        sink = sink + peak;
        samples += kFrames * kCh * kSrc;
    }
    return samples / Since(t0) / 1e6;
}

int CodecRank(VideoCodec c) { return c == VideoCodec::HEVC ? 0 : c == VideoCodec::H264 ? 1 : 2; }

double Bpp(VideoCodec c) { return c == VideoCodec::H264 ? 0.14 : c == VideoCodec::HEVC ? 0.10 : 0.08; }

uint32_t BitrateFor(VideoCodec c, uint32_t w, uint32_t h, uint32_t fps) {
    const double kbps = w * static_cast<double>(h) * fps * Bpp(c) / 1000.0;
    return std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(kbps / 1000.0)) * 1000, 6000, 150000);
}

std::wstring Fmt(double v) {
    wchar_t b[32];
    swprintf(b, 32, L"%.0f", v);
    return b;
}

} // namespace

BenchResult RunBenchmark(const HwCaps& caps, const DisplayInfo& display, const AudioDeviceInfo& outputDevice, std::atomic<float>* progress) {
    const auto start = Clock::now();
    BenchResult r;
    r.display = display;
    r.cpu = DetectCpu();
    if (progress) *progress = 0.02f;
    r.mixMsamples = MixThroughput();

    const uint32_t nw = display.width ? display.width : 1920, nh = display.height ? display.height : 1080;
    // One device per GPU, alive for the whole benchmark: drivers may still use a device for a
    // while after their encoder closed, so devices are only released at the very end.
    std::vector<ComPtr<ID3D11Device>> devices(caps.gpus.size());
    ComPtr<IDXGIFactory4> factory;
    CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    auto deviceFor = [&](int gpu) -> ID3D11Device* {
        if (gpu < 0 || gpu >= static_cast<int>(devices.size()) || !factory) return nullptr;
        if (!devices[gpu]) {
            const uint64_t l = caps.gpus[gpu].luid;
            LUID luid{static_cast<DWORD>(l & 0xFFFFFFFF), static_cast<LONG>(l >> 32)};
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)))) return nullptr;
            const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
            D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels, _countof(levels),
                              D3D11_SDK_VERSION, &devices[gpu], nullptr, nullptr);
            ComPtr<ID3D10Multithread> mt;
            if (devices[gpu] && SUCCEEDED(devices[gpu].As(&mt))) mt->SetMultithreadProtected(TRUE);
        }
        return devices[gpu].Get();
    };

    std::vector<const EncoderInfo*> todo;
    wchar_t only[128] = {};   // diagnostics: OPENREC_BENCH_ONLY=<part of the encoder name>
    GetEnvironmentVariableW(L"OPENREC_BENCH_ONLY", only, 128);
    for (const auto& e : caps.encoders)
        if (e.usable && (!only[0] || e.friendlyName.find(only) != std::wstring::npos)) todo.push_back(&e);
    for (size_t i = 0; i < todo.size(); ++i) {
        const EncoderInfo& e = *todo[i];
        EncoderBenchResult b;
        b.key = e.Key();
        b.name = e.friendlyName;
        b.codec = e.codec;
        b.hardware = e.hardware;
        b.tenBit = e.tenBit;
        b.zeroCopy = e.hardware && e.adapterLuid == display.adapterLuid;
        // Hardware: the display's own resolution. Software: at most 1080p (it is far slower).
        b.height = e.hardware ? nh : std::min<uint32_t>(nh, 1080);
        b.width = Even(nw * static_cast<double>(b.height) / nh);
        ID3D11Device* dev = e.hardware ? deviceFor(e.gpuIndex) : nullptr;
        b.fps = TimeEncoder(e, dev, b.width, b.height, e.hardware ? 240 : 60, e.hardware ? 2.0 : 3.0, b.error);
        if (b.fps <= 0 && b.height > 1080) {   // e.g. H.264 hardware limited to 4096 px wide
            b.height = 1080;
            b.width = Even(nw * 1080.0 / nh);
            b.error.clear();
            b.fps = TimeEncoder(e, dev, b.width, b.height, 240, 2.0, b.error);
        }
        r.encoders.push_back(b);
        if (progress) *progress = 0.05f + 0.9f * (i + 1) / todo.size();
    }

    // ---- recommendation
    Recommendation& rec = r.rec;
    const uint32_t hz = display.refreshHz ? display.refreshHz : 60;
    rec.fps = std::min<uint32_t>(60, hz);
    // Only H.264 8-bit is recommended: it plays everywhere (phones, messengers, browsers, every OS). HEVC,
    // AV1 and 10-bit stay available by hand in the settings.
    std::vector<const EncoderBenchResult*> order;
    for (const auto& b : r.encoders)
        if (b.fps > 0 && b.codec == VideoCodec::H264) order.push_back(&b);
    std::stable_sort(order.begin(), order.end(), [](const EncoderBenchResult* a, const EncoderBenchResult* b) {
        if (a->hardware != b->hardware) return a->hardware;
        if (CodecRank(a->codec) != CodecRank(b->codec)) return CodecRank(a->codec) < CodecRank(b->codec);
        if (a->zeroCopy != b->zeroCopy) return a->zeroCopy;
        return a->fps > b->fps;
    });
    // Headroom: while a game runs the GPU encoder shares the chip, so ask for 1.5x the target.
    const double need = rec.fps * 1.5;
    const EncoderBenchResult* pick = nullptr;
    uint32_t outH = 0;
    for (const auto* b : order) {
        const double atNative = b->fps * (static_cast<double>(b->width) * b->height) / (static_cast<double>(nw) * nh);
        if (atNative >= need) { pick = b; outH = 0; break; }
        if (nh > 1080) {
            const double at1080 = b->fps * (static_cast<double>(b->width) * b->height) / (Even(nw * 1080.0 / nh) * 1080.0);
            if (at1080 >= need && !pick) { pick = b; outH = 1080; }
        }
    }
    if (!pick && !order.empty()) {   // nothing reaches 60: best effort at 1080p / 30
        pick = order.front();
        outH = nh > 1080 ? 1080 : 0;
        rec.fps = std::min<uint32_t>(30, hz);
        rec.notes.push_back(trw(L"Ningún codificador llega a 60 fps con margen: se recomiendan 30 fps.",
                                L"No encoder reaches 60 fps with headroom: 30 fps recommended."));
    }
    if (pick) {
        rec.encoderKey = pick->key;
        rec.codec = pick->codec;
        rec.mode = pick->hardware ? EncoderMode::Hardware : EncoderMode::Software;
        rec.outputHeight = outH;
        const uint32_t oh = outH ? outH : nh, ow = Even(nw * static_cast<double>(oh) / nh);
        rec.tenBit = rec.hdr = display.hdr && pick->tenBit && pick->codec != VideoCodec::H264;
        rec.bitrateKbps = BitrateFor(pick->codec, ow, oh, rec.fps);
        rec.notes.push_back(pick->name + L": " + Fmt(pick->fps) + L" fps " + trw(L"medidos a ", L"measured at ") + std::to_wstring(pick->width) +
                            L"×" + std::to_wstring(pick->height) +
                            (pick->zeroCopy ? trw(L", en la misma GPU que la pantalla (copia cero)", L", on the display's GPU (zero copy)")
                                            : pick->hardware ? trw(L", en otra GPU (copia entre GPUs)", L", on another GPU (cross-GPU copy)")
                                                             : trw(L", por software en la CPU", L", software on the CPU")) +
                            L".");
        if (outH) rec.notes.push_back(trw(L"A resolución nativa no hay margen suficiente: se graba escalado a 1080p.",
                                          L"Not enough headroom at native resolution: recording is scaled to 1080p."));
        if (hz >= 120 && pick->fps * (static_cast<double>(pick->width) * pick->height) / (static_cast<double>(ow) * oh) >= 180)
            rec.notes.push_back(trw(L"Tu pantalla va a ", L"Your display runs at ") + std::to_wstring(hz) +
                                trw(L" Hz y el codificador tiene margen para grabar a 120 fps si lo prefieres (más bitrate).",
                                    L" Hz and the encoder has headroom to record at 120 fps if you prefer (more bitrate)."));
        if (rec.tenBit) rec.notes.push_back(trw(L"HDR activo en la pantalla: HDR10 de 10 bits.", L"HDR is on: 10-bit HDR10."));
        rec.notes.push_back(trw(L"Bitrate de ", L"Bitrate of ") + std::to_wstring(rec.bitrateKbps / 1000) +
                            trw(L" Mbps (VBR) para ", L" Mbps (VBR) for ") + std::to_wstring(ow) + L"×" + std::to_wstring(oh) + L" @ " +
                            std::to_wstring(rec.fps) + L" fps.");
        r.ok = true;
    }
    // Audio: follow the default output device's layout (a 5.1 / 7.1 setup records in surround).
    const uint32_t ch = outputDevice.channels;
    // AAC (the format every player and messenger reads) tops out at 5.1 here: a 7.1 device records 5.1.
    rec.audioChannels = ch >= 6 ? 6 : 2;
    rec.audioCodec = AudioCodec::AAC;
    if (!outputDevice.name.empty())
        rec.notes.push_back(trw(L"Audio: ", L"Audio: ") + outputDevice.name + L" (" + std::to_wstring(ch) + trw(L" canales) → ", L" channels) → ") +
                            (rec.audioChannels == 6 ? L"5.1 AAC" : trw(L"estéreo AAC", L"stereo AAC")) + L".");
    r.seconds = Since(start);
    if (progress) *progress = 1.0f;
    return r;
}

// ------------------------------------------------------------------ child-process benchmark

namespace {

std::vector<std::wstring> SplitBar(const std::wstring& s) {
    std::vector<std::wstring> out;
    size_t a = 0;
    for (;;) {
        const size_t b = s.find(L'\t', a);
        out.push_back(s.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a));
        if (b == std::wstring::npos) return out;
        a = b + 1;
    }
}

std::wstring NoBar(std::wstring s) {
    std::replace(s.begin(), s.end(), L'\t', L' ');
    std::replace(s.begin(), s.end(), L'\n', L' ');
    return s;
}

void WriteProgress(const std::wstring& path, float v) {
    if (FILE* f = OpenFile(path, L"wb")) {
        fwrite(&v, sizeof(v), 1, f);
        fclose(f);
    }
}

float ReadProgress(const std::wstring& path) {
    float v = 0;
    if (FILE* f = OpenFile(path, L"rb")) {
        if (fread(&v, sizeof(v), 1, f) != 1) v = 0;
        fclose(f);
    }
    return v;
}

} // namespace

bool SaveBenchResult(const BenchResult& r, const std::wstring& path) {
    std::wstring t;
    // Fields are sanitised one by one (NoBar), so a tab only ever separates them.
    auto kv = [&](const wchar_t* k, const std::wstring& v) { t += std::wstring(k) + L"=" + v + L"\n"; };
    kv(L"ok", std::to_wstring(r.ok));
    kv(L"mix", std::to_wstring(r.mixMsamples));
    kv(L"seconds", std::to_wstring(r.seconds));
    for (const auto& e : r.encoders)
        kv(L"enc", std::to_wstring(static_cast<int>(e.codec)) + L"\t" + std::to_wstring(e.hardware) + L"\t" + std::to_wstring(e.zeroCopy) + L"\t" +
                       std::to_wstring(e.tenBit) + L"\t" + std::to_wstring(e.width) + L"\t" + std::to_wstring(e.height) + L"\t" +
                       std::to_wstring(e.fps) + L"\t" + NoBar(e.key) + L"\t" + NoBar(e.name) + L"\t" + NoBar(e.error));
    const Recommendation& c = r.rec;
    kv(L"rec", NoBar(c.encoderKey) + L"\t" + std::to_wstring(static_cast<int>(c.codec)) + L"\t" + std::to_wstring(static_cast<int>(c.mode)) + L"\t" +
                   std::to_wstring(c.fps) + L"\t" + std::to_wstring(c.outputHeight) + L"\t" + std::to_wstring(c.bitrateKbps) + L"\t" +
                   std::to_wstring(c.tenBit) + L"\t" + std::to_wstring(c.hdr) + L"\t" + std::to_wstring(c.audioChannels) + L"\t" +
                   std::to_wstring(static_cast<int>(c.audioCodec)));
    for (const auto& n : c.notes) kv(L"note", NoBar(n));
    const std::string utf8 = ToUtf8(t);
    const std::wstring tmp = path + L".tmp";
    FILE* f = OpenFile(tmp, L"wb");
    if (!f) return false;
    fwrite(utf8.data(), 1, utf8.size(), f);
    fclose(f);
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;   // never half-written
}

bool LoadBenchResult(const std::wstring& path, BenchResult& r) {
    FILE* f = OpenFile(path, L"rb");
    if (!f) return false;
    std::string bytes;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) bytes.append(buf, n);
    fclose(f);
    const std::wstring text = FromUtf8(bytes);
    bool any = false;
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find(L'\n', a);
        if (b == std::wstring::npos) b = text.size();
        const std::wstring line = text.substr(a, b - a);
        a = b + 1;
        const size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        const std::wstring k = line.substr(0, eq), v = line.substr(eq + 1);
        any = true;
        if (k == L"ok") r.ok = v == L"1";
        else if (k == L"mix") r.mixMsamples = _wtof(v.c_str());
        else if (k == L"seconds") r.seconds = _wtof(v.c_str());
        else if (k == L"note") r.rec.notes.push_back(v);
        else if (k == L"enc") {
            const auto p = SplitBar(v);
            if (p.size() < 10) continue;
            EncoderBenchResult e;
            e.codec = static_cast<VideoCodec>(_wtoi(p[0].c_str()));
            e.hardware = p[1] == L"1";
            e.zeroCopy = p[2] == L"1";
            e.tenBit = p[3] == L"1";
            e.width = _wtoi(p[4].c_str());
            e.height = _wtoi(p[5].c_str());
            e.fps = _wtof(p[6].c_str());
            e.key = p[7];
            e.name = p[8];
            e.error = p[9];
            r.encoders.push_back(e);
        } else if (k == L"rec") {
            const auto p = SplitBar(v);
            if (p.size() < 10) continue;
            Recommendation& c = r.rec;
            c.encoderKey = p[0];
            c.codec = static_cast<VideoCodec>(_wtoi(p[1].c_str()));
            c.mode = static_cast<EncoderMode>(_wtoi(p[2].c_str()));
            c.fps = _wtoi(p[3].c_str());
            c.outputHeight = _wtoi(p[4].c_str());
            c.bitrateKbps = _wtoi(p[5].c_str());
            c.tenBit = p[6] == L"1";
            c.hdr = p[7] == L"1";
            c.audioChannels = _wtoi(p[8].c_str());
            c.audioCodec = static_cast<AudioCodec>(_wtoi(p[9].c_str()));
        }
    }
    return any;
}

int RunBenchWorker(int argc, wchar_t** argv) {
    if (argc < 5) return 2;
    const std::wstring out = argv[2], prog = argv[3];
    const uint32_t di = static_cast<uint32_t>(_wtoi(argv[4]));
    if (argc >= 6) SetLang(std::wstring(argv[5]) == L"en" ? Lang::En : Lang::Es);
    HwCaps hw;
    DetectHardware(hw);
    ProbeEncoders(hw);
    const auto displays = ListDisplays();
    const DisplayInfo d = di < displays.size() ? displays[di] : DisplayInfo{};
    AudioDeviceInfo dev;
    for (const auto& a : ListAudioEndpoints(false))
        if (a.isDefault) dev = a;
    // progress through a tiny file the GUI polls
    std::atomic<float> progress{0.0f};
    std::atomic<bool> done{false};
    std::thread reporter([&] {
        while (!done) {
            WriteProgress(prog, progress.load());
            Sleep(150);
        }
    });
    const BenchResult r = RunBenchmark(hw, d, dev, &progress);
    done = true;
    reporter.join();
    return SaveBenchResult(r, out) ? 0 : 3;
}

BenchResult RunBenchmarkIsolated(uint32_t displayIndex, std::atomic<float>* progress) {
    wchar_t tmp[MAX_PATH], exe[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::wstring base = std::wstring(tmp) + L"OpenRec.bench." + std::to_wstring(GetCurrentProcessId());
    const std::wstring out = base + L".txt", prog = base + L".progress";
    BenchResult r;
    constexpr int kAttempts = 3;   // a driver fault is intermittent: a new process usually passes
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        DeleteFileW(out.c_str());
        DeleteFileW(prog.c_str());
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --bench-worker \"" + out + L"\" \"" + prog + L"\" " + std::to_wstring(displayIndex) +
                           (CurrentLang() == Lang::En ? L" en" : L" es");
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) break;
        while (WaitForSingleObject(pi.hProcess, 150) == WAIT_TIMEOUT)
            if (progress) *progress = std::max(progress->load(), ReadProgress(prog) * 0.98f);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (code == 0 && LoadBenchResult(out, r)) break;
        r = BenchResult{};
        r.rec.notes.push_back(trw(L"El benchmark se cerró por un fallo de un driver de vídeo (código ",
                                  L"The benchmark was closed by a video driver fault (code ") +
                              std::to_wstring(code) + L"); " + (attempt + 1 < kAttempts ? trw(L"reintentando.", L"retrying.") : trw(L"prueba de nuevo.", L"try again.")));
        if (progress) *progress = 0.0f;
    }
    DeleteFileW(out.c_str());
    DeleteFileW(prog.c_str());
    if (progress) *progress = 1.0f;
    return r;
}

void ApplyRecommendation(const Recommendation& r, Settings& s) {
    if (r.encoderKey.empty()) return;
    if (s.preset == kDefaultPreset) s.preset.clear();   // no longer the built-in default
    s.recordKind = RecordKind::Video;
    s.codec = r.codec;
    s.encoderMode = r.mode;
    s.encoderKey = r.encoderKey;
    s.fps = r.fps;
    s.outputHeight = r.outputHeight;
    s.rateControl = RateControl::VBR;
    s.bitrateKbps = r.bitrateKbps;
    s.tenBit = r.tenBit;
    s.hdr = r.hdr;
    s.audioChannels = r.audioChannels;
    s.audioCodec = r.audioCodec;
}
