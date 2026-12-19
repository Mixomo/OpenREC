// The Trim page: opens the last recording (or any file you import), plays it, lets you cut its two ends
// and saves the cut as a new file next to the original. Audio files are trimmed the same way.
// Playback: the sound comes from ffplay (no window); the picture of a video comes from an ffmpeg pipe
// of small frames, shown in the monitor.
#include "app.h"

#include "fluent.h"
#include "remux.h"

#include <d3d11.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"

using Microsoft::WRL::ComPtr;
using namespace fl;

namespace {

constexpr double kMinKeep = 0.05;        // the kept part is never shorter than this (seconds)
constexpr size_t kPeakBins = 6000;       // waveform resolution (slices over the whole file)
constexpr double kZoomMin = 1, kZoomMax = 600;   // pixels per second of the bar

struct TrimState {
    std::wstring path;
    MediaInfo info;
    double start = 0, end = 0, playhead = 0;   // seconds; the kept part is [start, end)
    enum class Drag { None, Start, End, Head } drag = Drag::None;
    bool autoLoaded = false;
    std::wstring message;
    double px = 0;                             // bar zoom: pixels per second
    bool fit = true;                           // the bar follows the window's width until the user zooms

    // monitor
    std::future<bool> previewJob;
    std::wstring previewPng, shownKey, wantedKey, jobKey;
    ComPtr<ID3D11ShaderResourceView> srv;
    int srvW = 0, srvH = 0;

    // waveform of the audio (peak per slice, 0..1), computed in the background
    std::vector<float> peaks;
    std::future<std::vector<float>> peaksJob;

    // playback
    bool playing = false;
    HANDLE player = nullptr;                   // ffplay: the sound
    double playFrom = 0;
    std::chrono::steady_clock::time_point playStart;
    std::thread feedThread;                    // reads the video frames from ffmpeg's pipe
    std::atomic<bool> feedStop{false};
    std::mutex feedMx;
    std::vector<uint8_t> feedBuf;              // newest frame (BGRA, feedW x feedH: the video's own size)
    int feedW = 0, feedH = 0;
    uint64_t feedSeq = 0, feedShown = 0;
    HANDLE feedProc = nullptr;
    ComPtr<ID3D11Texture2D> feedTex;
    ComPtr<ID3D11ShaderResourceView> feedSrv;
    int feedTexW = 0, feedTexH = 0;

    // save
    std::future<bool> saveJob;
    std::wstring saveOut;
    std::wstring saveDone, saveError;
    std::chrono::steady_clock::time_point saveStart;
};

TrimState TS;

std::string Utf8(const std::wstring& w) { return ToUtf8(w); }

// "mm:ss.cc"
std::string Tc(double t) {
    if (t < 0) t = 0;
    const int cs = static_cast<int>(std::round(t * 100));
    char b[32];
    snprintf(b, sizeof(b), "%02d:%02d.%02d", cs / 6000, (cs / 100) % 60, cs % 100);
    return b;
}

bool IsAudioExt(const std::wstring& ext) {
    static const wchar_t* const exts[] = {L".m4a", L".wav", L".flac", L".mp3", L".ac3", L".aac", L".ogg", L".opus"};
    for (const wchar_t* e : exts)
        if (ext == e) return true;
    return false;
}

bool IsMediaExt(const std::wstring& ext) {
    static const wchar_t* const exts[] = {L".mp4", L".mkv", L".mov", L".avi", L".webm", L".mpg", L".mpeg", L".ts", L".m2ts"};
    for (const wchar_t* e : exts)
        if (ext == e) return true;
    return IsAudioExt(ext);
}

std::wstring Lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    return s;
}

// Decodes a PNG into a shader resource view on the renderer's device (WIC).
bool LoadPng(const std::wstring& path, ComPtr<ID3D11ShaderResourceView>& srv, int& w, int& h) {
    ID3D11Device* dev = UiDevice();
    if (!dev) return false;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec))) return false;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return false;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(&conv))) return false;
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom)))
        return false;
    UINT W = 0, H = 0;
    conv->GetSize(&W, &H);
    if (!W || !H) return false;
    std::vector<BYTE> px(static_cast<size_t>(W) * H * 4);
    if (FAILED(conv->CopyPixels(nullptr, W * 4, static_cast<UINT>(px.size()), px.data()))) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = W;
    td.Height = H;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{px.data(), W * 4, 0};
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(dev->CreateTexture2D(&td, &sd, &tex))) return false;
    if (FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, &srv))) return false;
    w = static_cast<int>(W);
    h = static_cast<int>(H);
    return true;
}

std::wstring PreviewPath() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    return std::wstring(tmp) + L"openrec-trim-preview.png";
}

// ---- playback -----------------------------------------------------------------------------------------

// Reads exactly n bytes from a pipe; false at the end of the stream or on error.
bool ReadFull(HANDLE h, uint8_t* dst, size_t n) {
    size_t got = 0;
    while (got < n) {
        DWORD r = 0;
        if (!ReadFile(h, dst + got, static_cast<DWORD>(n - got), &r, nullptr) || r == 0) return false;
        got += r;
    }
    return true;
}

// Starts ffmpeg producing the video from `from` for `len` seconds, as raw frames at the video's own size and
// frame rate (-re: paced like playback), into the feed buffer.
void StartFeed(double from, double len) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    TS.feedW = TS.info.width;
    TS.feedH = TS.info.height;
    if (TS.feedW <= 0 || TS.feedH <= 0) {
        CloseHandle(rd);
        CloseHandle(wr);
        if (nul) CloseHandle(nul);
        return;
    }
    const size_t frameBytes = static_cast<size_t>(TS.feedW) * TS.feedH * 4;
    const std::wstring args = L"-hide_banner -nostdin -loglevel error -re -ss " + std::to_wstring(from) + L" -t " + std::to_wstring(len) +
                              L" -i \"" + TS.path + L"\" -an -f rawvideo -pix_fmt bgra pipe:1";
    std::wstring buf = L"\"" + FfmpegPath() + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = nul ? nul : wr;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        TS.feedProc = pi.hProcess;
        TS.feedStop = false;
        {
            std::lock_guard<std::mutex> lk(TS.feedMx);
            TS.feedBuf.clear();
            TS.feedSeq = 0;
            TS.feedShown = 0;
        }
        TS.feedThread = std::thread([rd, frameBytes] {
            std::vector<uint8_t> frame;
            for (;;) {
                frame.resize(frameBytes);   // after a swap it may hold the old frame's storage
                if (TS.feedStop || !ReadFull(rd, frame.data(), frame.size())) break;
                std::lock_guard<std::mutex> lk(TS.feedMx);
                TS.feedBuf.swap(frame);   // the newest frame; the old one is reused for the next read
                ++TS.feedSeq;
            }
            CloseHandle(rd);
        });
    } else {
        CloseHandle(rd);
    }
    CloseHandle(wr);
    if (nul) CloseHandle(nul);
}

void StopFeed() {
    TS.feedStop = true;
    if (TS.feedProc) {
        TerminateProcess(TS.feedProc, 0);   // the pipe breaks, so the reader thread ends
        CloseHandle(TS.feedProc);
        TS.feedProc = nullptr;
    }
    if (TS.feedThread.joinable()) TS.feedThread.join();
}

// Puts the newest video frame on the monitor's texture (only when a new one has arrived).
void UploadFeedFrame() {
    ID3D11Device* dev = UiDevice();
    ID3D11DeviceContext* ctx = UiContext();
    if (!dev || !ctx) return;
    if (!TS.feedTex || TS.feedTexW != TS.feedW || TS.feedTexH != TS.feedH) {
        TS.feedTex.Reset();
        TS.feedSrv.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = TS.feedW;
        td.Height = TS.feedH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &TS.feedTex))) return;
        if (FAILED(dev->CreateShaderResourceView(TS.feedTex.Get(), nullptr, &TS.feedSrv))) return;
        TS.feedTexW = TS.feedW;
        TS.feedTexH = TS.feedH;
    }
    std::lock_guard<std::mutex> lk(TS.feedMx);
    if (TS.feedBuf.empty() || TS.feedSeq == TS.feedShown) return;
    ctx->UpdateSubresource(TS.feedTex.Get(), 0, nullptr, TS.feedBuf.data(), TS.feedW * 4, 0);
    TS.feedShown = TS.feedSeq;
    TS.srv = TS.feedSrv;
    TS.srvW = TS.feedW;
    TS.srvH = TS.feedH;
}

void StopPlayback() {
    if (TS.player) {
        TerminateProcess(TS.player, 0);
        CloseHandle(TS.player);
        TS.player = nullptr;
    }
    StopFeed();
    TS.playing = false;
    TS.shownKey.clear();   // the monitor goes back to the still frame of the playhead
}

void StartPlayback() {
    if (TS.playing) {
        StopPlayback();
        return;
    }
    if (TS.path.empty()) return;
    double from = TS.playhead;
    if (from >= TS.end - kMinKeep) from = TS.start;   // at the end: play the cut again from its start
    const double len = TS.end - from;
    if (len < kMinKeep) return;
    const std::wstring exe = ExeDir() + L"\\ffplay.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        TS.message = trw(L"Falta ffplay.exe junto a OpenREC.exe: no se puede reproducir.",
                         L"ffplay.exe is missing next to OpenREC.exe: playback is not possible.");
        return;
    }
    // the sound only: ffplay never opens a window (-nodisp); the picture comes from StartFeed
    std::wstring args = L"\"" + exe + L"\" -hide_banner -loglevel quiet -autoexit -nodisp -ss " + std::to_wstring(from) + L" -t " +
                        std::to_wstring(len) + L" -i \"" + TS.path + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        TS.player = pi.hProcess;
    }
    if (TS.info.hasVideo) StartFeed(from, len);
    TS.playing = true;
    TS.playFrom = from;
    TS.playStart = std::chrono::steady_clock::now();
}

// While it plays, the playhead follows the clock from the start time, and stops at the end of the cut.
void FollowPlayback() {
    if (!TS.playing) return;
    const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - TS.playStart).count();
    TS.playhead = std::min(TS.end, TS.playFrom + el);
    if (TS.playhead >= TS.end - 0.01) StopPlayback();
}

// ---- files --------------------------------------------------------------------------------------------

// Opens a file: probes it, puts the cut on the whole of it and starts the waveform for its audio.
bool OpenFile(const std::wstring& file) {
    const MediaInfo info = ProbeMedia(file);
    if (!info.ok) {
        TS.message = trw(L"No se pudo leer el archivo (no es un vídeo ni un audio que ffmpeg entienda).",
                         L"Could not read the file (not a video or audio file ffmpeg understands).");
        return false;
    }
    StopPlayback();
    TS.path = file;
    TS.info = info;
    TS.start = 0;
    TS.end = info.duration;
    TS.playhead = 0;
    TS.px = 0;
    TS.fit = true;   // fit the window
    TS.message.clear();
    TS.saveDone.clear();
    TS.saveError.clear();
    TS.srv.Reset();
    TS.shownKey.clear();
    TS.wantedKey.clear();
    TS.peaks.clear();
    TS.peaksJob = info.hasAudio ? std::async(std::launch::async, [file, d = info.duration] { return AudioPeaks(file, d, kPeakBins); })
                                : std::future<std::vector<float>>();
    return true;
}

// The newest recording (or audio file) in the output folder.
bool LoadLastRecording() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path newest;
    fs::file_time_type newestTime{};
    for (const auto& e : fs::directory_iterator(g.s.ResolvedOutputDir(), ec)) {
        if (!e.is_regular_file(ec)) continue;
        if (!IsMediaExt(Lower(e.path().extension().wstring()))) continue;
        const auto t = e.last_write_time(ec);
        if (newest.empty() || t > newestTime) {
            newest = e.path();
            newestTime = t;
        }
    }
    if (newest.empty()) {
        TS.message = trw(L"No hay grabaciones en la carpeta de salida: importa un archivo.",
                         L"No recordings in the output folder: import a file.");
        return false;
    }
    return OpenFile(newest.wstring());
}

// Keeps the monitor on the frame under the playhead (video only), extracted by ffmpeg in the background.
void UpdatePreview() {
    if (TS.previewJob.valid() && TS.previewJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const bool ok = TS.previewJob.get();
        if (ok && LoadPng(TS.previewPng, TS.srv, TS.srvW, TS.srvH)) TS.shownKey = TS.jobKey;
        else if (!ok) TS.shownKey.clear();
    }
    if (TS.path.empty() || !TS.info.hasVideo) {
        TS.srv.Reset();
        return;
    }
    if (TS.playing) {   // the picture is the playing video
        UploadFeedFrame();
        return;
    }
    const long long frame = std::llround(TS.playhead * 10);   // a tenth of a second is close enough to scrub
    const std::wstring key = TS.path + L"|" + std::to_wstring(frame);
    TS.wantedKey = key;
    if (key == TS.shownKey || TS.previewJob.valid()) return;
    TS.previewPng = PreviewPath();
    TS.jobKey = key;
    const std::wstring args = L"-hide_banner -nostdin -y -loglevel error -ss " + std::to_wstring(frame / 10.0) + L" -i \"" + TS.path +
                              L"\" -frames:v 1 \"" + TS.previewPng + L"\"";   // the video's own size
    TS.previewJob = std::async(std::launch::async, [args] {
        std::wstring err;
        return RunFfmpeg(args, err);
    });
}

// "name-trim.mp4" (or .m4a for audio) next to the original; a number is added if that name is taken.
std::wstring TrimOutputPath() {
    namespace fs = std::filesystem;
    const fs::path in(TS.path);
    const std::wstring ext = TS.info.hasVideo ? L".mp4" : L".m4a";
    const std::wstring stem = in.stem().wstring();
    fs::path out = in.parent_path() / (stem + L"-trim" + ext);
    for (int n = 2; fs::exists(out); ++n) out = in.parent_path() / (stem + L"-trim " + std::to_wstring(n) + ext);
    return out.wstring();
}

// Saves the kept part. Video is re-encoded (H.264 / AAC) so the cut is exact; audio becomes AAC in M4A.
void SaveTrim() {
    const double len = TS.end - TS.start;
    if (len < kMinKeep) {
        TS.saveError = trw(L"El recorte es demasiado corto.", L"The cut is too short.");
        return;
    }
    StopPlayback();
    TS.saveOut = TrimOutputPath();
    const std::wstring from = std::to_wstring(TS.start), dur = std::to_wstring(len);
    std::wstring args = L"-hide_banner -nostdin -y -loglevel error -ss " + from + L" -i \"" + TS.path + L"\" -t " + dur;
    if (TS.info.hasVideo)
        args += L" -map 0:v:0 -map 0:a? -c:v libx264 -preset medium -crf 18 -pix_fmt yuv420p -c:a aac -b:a 192k -movflags +faststart";
    else
        args += L" -vn -c:a aac -b:a 192k";
    args += L" \"" + TS.saveOut + L"\"";
    TS.saveDone.clear();
    TS.saveError.clear();
    TS.saveStart = std::chrono::steady_clock::now();
    TS.saveJob = std::async(std::launch::async, [args] {
        std::wstring err;
        return RunFfmpeg(args, err);
    });
}

// ---- timeline bar -------------------------------------------------------------------------------------

// The bar: the whole file on a grey background, the kept part in the accent colour with the waveform on it,
// two white handles and the playhead. Zoom: buttons, slider or the mouse wheel (around the pointer);
// right-drag pans. The bar sits in a scrolling window.
void DrawBar(float s) {
    const double dur = std::max(TS.info.duration, 0.001);
    const float avail = ImGui::GetContentRegionAvail().x;
    // fit mode: the whole file spans the current width (re-computed when the window changes size)
    // the smallest zoom is the one where the whole file exactly spans the window: no empty space after it
    const double lo = std::max(0.05, avail / dur);
    if (TS.fit || TS.px <= 0) TS.px = lo;
    TS.px = std::clamp(TS.px, lo, kZoomMax);

    // zoom row: − slider +
    const float btnW = ImGui::GetFrameHeight() * 1.2f, sp = ImGui::GetStyle().ItemInnerSpacing.x;
    if (ImGui::Button("−##zoomout", ImVec2(btnW, 0))) {
        TS.px = std::max(lo, TS.px / 1.25);
        TS.fit = false;
    }
    ImGui::SameLine(0, sp);
    ImGui::SetNextItemWidth(std::max(60 * s, avail - 2 * btnW - 2 * sp));
    float z = static_cast<float>(TS.px);
    if (ImGui::SliderFloat("##zoom", &z, static_cast<float>(lo), static_cast<float>(kZoomMax), "%.0f px/s",
                           ImGuiSliderFlags_Logarithmic)) {
        TS.px = std::clamp(static_cast<double>(std::round(z)), lo, kZoomMax);
        TS.fit = false;
    }
    ImGui::SameLine(0, sp);
    if (ImGui::Button("+##zoomin", ImVec2(btnW, 0))) {
        TS.px = std::min(kZoomMax, TS.px * 1.25);
        TS.fit = false;
    }

    const float rulerH = 22 * s, barH = 112 * s;   // twice the height: the waveform reads better
    const float winH = rulerH + barH + ImGui::GetStyle().ScrollbarSize + 8 * s;
    ImGui::BeginChild("##barwin", ImVec2(avail, winH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const float winL = ImGui::GetWindowPos().x;
    const double px = TS.px;
    const float contentW = std::max(avail, static_cast<float>(dur * px));
    const ImVec2 p = ImGui::GetCursorScreenPos();   // before the bar: the cursor moves after it
    auto xOf = [&](double t) { return p.x + static_cast<float>(t * px); };
    ImGui::InvisibleButton("##bar", ImVec2(contentW, rulerH + barH));
    const bool hovered = ImGui::IsItemHovered();
    const ImGuiIO& io = ImGui::GetIO();
    const float mx = io.MousePos.x;

    // wheel: zoom around the pointer; right-drag: pan
    if (hovered && io.MouseWheel != 0) {
        TS.fit = false;
        const double tUnder = (mx - p.x) / px;
        TS.px = std::clamp(TS.px * std::pow(1.2, static_cast<double>(io.MouseWheel)), lo, kZoomMax);
        ImGui::SetScrollX(static_cast<float>(tUnder * TS.px - (mx - winL)));
    }
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Right)) ImGui::SetScrollX(ImGui::GetScrollX() - io.MouseDelta.x);

    // colours from the theme: the kept block is the accent (red in OpenREC, Windows' accent otherwise),
    // the handles are white in both
    const ImU32 colBlock = ImGui::ColorConvertFloat4ToU32(T.accent);
    const ImU32 colBar = ImGui::ColorConvertFloat4ToU32(T.card);
    const ImU32 colText = ImGui::ColorConvertFloat4ToU32(T.textDim);
    const ImU32 colTick = ImGui::ColorConvertFloat4ToU32(T.textFaint);
    const ImU32 colHead = ImGui::ColorConvertFloat4ToU32(T.text);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float top = p.y + rulerH, bot = top + barH;

    dl->AddRectFilled(p, ImVec2(p.x + contentW, bot), colBar, 4 * s);
    // ruler: only the labels that fit whole inside the visible window
    const double step = [&] {
        static const double steps[] = {0.1, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600};
        const double minPx = ImGui::CalcTextSize("00:00.00").x + 16 * s;
        for (double st : steps)
            if (st * px >= minPx) return st;
        return 600.0;
    }();
    const float visR = winL + avail;
    const double tFirst = std::max(0.0, std::floor((winL - p.x) / px / step) * step);
    for (double t = tFirst; t <= dur + 1e-9 && xOf(t) <= visR; t += step) {
        const float x = xOf(t);
        dl->AddLine(ImVec2(x, p.y + rulerH - 6 * s), ImVec2(x, p.y + rulerH), colTick);
        const std::string label = Tc(t);
        const float tw = ImGui::CalcTextSize(label.c_str()).x;
        if (x + 3 * s >= winL && x + 3 * s + tw <= visR - 2 * s) dl->AddText(ImVec2(x + 3 * s, p.y + 2 * s), colText, label.c_str());
    }

    // the kept block, with the cut-away parts dimmed
    const float x0 = xOf(TS.start), x1 = xOf(TS.end);
    dl->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bot), colBlock);
    dl->AddRectFilled(ImVec2(p.x, top), ImVec2(x0, bot), IM_COL32(0, 0, 0, 120));
    dl->AddRectFilled(ImVec2(x1, top), ImVec2(p.x + contentW, bot), IM_COL32(0, 0, 0, 120));

    // waveform, only for the columns on screen: white on the kept block, grey outside it
    if (!TS.peaks.empty()) {
        const size_t bins = TS.peaks.size();
        const float yMid = top + barH * 0.5f, amp = barH * 0.45f;
        const int i0 = std::max(0, static_cast<int>(winL - p.x)), i1 = std::min(static_cast<int>(contentW), static_cast<int>(winL - p.x + avail) + 1);
        for (int i = i0; i < i1; ++i) {
            const double t = static_cast<double>(i) / px;
            if (t >= dur) break;
            const bool inside = t >= TS.start && t < TS.end;
            const size_t bi = std::min(bins - 1, static_cast<size_t>(t / dur * bins));
            const float a = TS.peaks[bi] * amp;
            const float x = p.x + static_cast<float>(i);
            dl->AddLine(ImVec2(x, yMid - a), ImVec2(x, yMid + a), inside ? IM_COL32(255, 255, 255, 220) : colTick);
        }
    }

    // handles and playhead
    const float hw = 8 * s;
    dl->AddRectFilled(ImVec2(x0 - hw / 2, top), ImVec2(x0 + hw / 2, bot), IM_COL32_WHITE, 3 * s);
    dl->AddRectFilled(ImVec2(x1 - hw / 2, top), ImVec2(x1 + hw / 2, bot), IM_COL32_WHITE, 3 * s);
    const float phx = xOf(TS.playhead);
    dl->AddLine(ImVec2(phx, p.y), ImVec2(phx, bot), colHead, 2 * s);

    // left drag: the handle or playhead nearest the pointer (within 10 px); a click elsewhere moves the playhead
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const float dStart = std::fabs(mx - x0), dEnd = std::fabs(mx - x1), dHead = std::fabs(mx - phx);
        if (dStart <= 10 * s && dStart <= dEnd) TS.drag = TrimState::Drag::Start;
        else if (dEnd <= 10 * s) TS.drag = TrimState::Drag::End;
        else TS.drag = TrimState::Drag::Head;
        (void)dHead;
    }
    if (TS.drag != TrimState::Drag::None && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const double t = std::clamp((mx - p.x) / px, 0.0, dur);
        switch (TS.drag) {
            case TrimState::Drag::Start: TS.start = std::min(t, TS.end - kMinKeep); TS.playhead = TS.start; break;
            case TrimState::Drag::End: TS.end = std::max(t, TS.start + kMinKeep); TS.playhead = TS.end; break;
            case TrimState::Drag::Head: TS.playhead = t; break;
            default: break;
        }
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) TS.drag = TrimState::Drag::None;
    if (hovered && (std::fabs(mx - x0) <= 10 * s || std::fabs(mx - x1) <= 10 * s)) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    ImGui::EndChild();
}

// The monitor shows the video at its own aspect ratio (the box follows it), at the size the picture has.
void DrawMonitor(float s) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float ar = TS.info.width > 0 && TS.info.height > 0 ? static_cast<float>(TS.info.width) / TS.info.height : 16.0f / 9.0f;
    const float maxH = 360 * s;
    const float w = std::min(avail, maxH * ar), h = w / ar;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - w) * 0.5f);   // centred in the card
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(0, 0, 0, 255), 6 * s);
    if (TS.srv) {
        dl->AddImage(reinterpret_cast<ImTextureID>(TS.srv.Get()), p, ImVec2(p.x + w, p.y + h));
    } else {
        const char* hint = tr("Solo audio", "Audio only");
        if (TS.info.hasVideo) hint = tr("Cargando imagen…", "Loading picture…");
        const ImVec2 ts = ImGui::CalcTextSize(hint);
        dl->AddText(ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), IM_COL32(180, 180, 185, 255), hint);
    }
    ImGui::Dummy(ImVec2(w, h));
}

}  // namespace

void PageTrim() {
    const float s = Scale();
    if (!TS.autoLoaded) {   // the last recording opens by itself the first time the page is shown
        TS.autoLoaded = true;
        if (TS.path.empty()) LoadLastRecording();
    }
    UpdatePreview();
    if (TS.peaksJob.valid() && TS.peaksJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) TS.peaks = TS.peaksJob.get();
    FollowPlayback();
    if (!TS.path.empty() && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Space, false)) StartPlayback();
    Section(tr("Recortar", "Trim"));

    BeginCard("trim-open");
    ImGui::PushTextWrapPos(0.0f);
    if (AccentButton(tr("Importar audio o vídeo…", "Import audio or video…"), ImVec2(-FLT_MIN, 0))) {
        std::wstring file;
        if (PickMediaFile(file)) OpenFile(file);
    }
    if (ImGui::Button(tr("Última grabación", "Last recording"), ImVec2(-FLT_MIN, 0))) LoadLastRecording();
    if (!TS.message.empty()) ImGui::TextColored(ImVec4(1, 0.8f, 0.4f, 1), "%s", Utf8(TS.message).c_str());
    ImGui::PopTextWrapPos();
    EndCard();

    if (TS.path.empty()) return;

    BeginCard("trim-file");
    ImGui::PushTextWrapPos(0.0f);
    const std::string name = Utf8(std::filesystem::path(TS.path).filename().wstring());
    ImGui::TextUnformatted(name.c_str());
    ImGui::TextDisabled("%s  ·  %s", tr("Duración", "Duration"), Tc(TS.info.duration).c_str());
    if (AccentButton(TS.playing ? tr("Detener", "Stop") : tr("Reproducir (espacio)", "Play (space)"), ImVec2(-FLT_MIN, 0))) StartPlayback();
    ImGui::PopTextWrapPos();
    if (TS.info.hasVideo) DrawMonitor(s);
    ImGui::Spacing();
    DrawBar(s);
    ImGui::Spacing();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::Text("%s %s   %s %s   %s %s", tr("Inicio", "Start"), Tc(TS.start).c_str(), tr("Fin", "End"), Tc(TS.end).c_str(),
                tr("Duración", "Length"), Tc(TS.end - TS.start).c_str());
    ImGui::PopTextWrapPos();
    EndCard();

    BeginCard("trim-save");
    ImGui::PushTextWrapPos(0.0f);
    const bool running = TS.saveJob.valid();
    if (running && TS.saveJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        if (TS.saveJob.get()) TS.saveDone = TS.saveOut;
        else TS.saveError = trw(L"ffmpeg no pudo guardar el recorte.", L"ffmpeg could not save the cut.");
    }
    ImGui::BeginDisabled(running);
    if (AccentButton(tr("Guardar recorte", "Save cut"), ImVec2(220 * s, 0))) SaveTrim();
    ImGui::EndDisabled();
    if (running) {
        const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - TS.saveStart).count();
        ImGui::SameLine();
        ImGui::Text("%s  %s", tr("Guardando…", "Saving…"), Tc(static_cast<double>(secs)).c_str());
    }
    if (!TS.saveDone.empty()) ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.5f, 1), "%s", Utf8(TS.saveDone).c_str());
    if (!TS.saveError.empty()) ImGui::TextColored(ImVec4(1, 0.45f, 0.45f, 1), "%s", Utf8(TS.saveError).c_str());
    ImGui::PopTextWrapPos();
    EndCard();
}
