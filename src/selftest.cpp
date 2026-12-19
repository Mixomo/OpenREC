// Headless test mode used by the build checks:
// OpenRec.exe --selftest <log> [key=value ...]
//   codec=h264|hevc|av1  encoder=<name part>  seconds=3  fps=60  height=0|<lower height>  bits=8|10  vsync=1|0  dda=1 (Desktop Duplication)
//   hdrmode=1 (HDR10 when the display is HDR)  hdr=1 (force HDR10 output)  fp16=1 (force FP16 capture)
//   rc=cbr|vbr|quality  mbps=N  aspect=16:9|9:16
//   mode=display|window  target=<part of window title or exe>  display=<index>  game=1 (game capture hook)  vklayer=1|0 (register the Vulkan layer, exit)
//   src=out[:<device name part>],in[:<part>],app[:<exe>]   (audio sources; default: the default output)
//   audio=0 (no audio)  mic=1 (adds the default microphone)  channels=2|6|8  acodec=aac|flac|alac
//   compare=grid|split|files cfps=120,60,30,24 (frame rate comparison)
//   overlay=1 (burn the metrics panel in)  sensors=1 (log a sensor reading)  listaudio=1
#include "audio.h"
#include "benchmark.h"
#include "capture.h"
#include "cpu_tune.h"
#include "config.h"
#include "hw_caps.h"
#include "input.h"
#include "overlay.h"
#include "pawnio.h"
#include "recorder.h"
#include "screenshot.h"
#include "sensors.h"
#include "export.h"
#include "game_capture.h"
#include "telemetry.h"
#include "video_encoder.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <thread>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <map>
#include <string>
#include <vector>

namespace {

void AppendLog(const std::wstring& path, const std::wstring& text) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"ab") != 0 || !f) return;
    std::string utf8 = ToUtf8(text);
    fwrite(utf8.data(), 1, utf8.size(), f);
    fclose(f);
}

std::wstring Lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

bool Contains(const std::wstring& hay, const std::wstring& needle) { return Lower(hay).find(Lower(needle)) != std::wstring::npos; }

// Plays a test signal on a render device in its own mix format: channel c gets a 440 Hz sine with
// amplitude 0.1 * (c + 1), so each channel has a known level (-20.0, -14.0, -10.5, -8.0, -6.0,
// -4.4, -3.1, -1.9 dBFS) and a wrong channel mapping shows up in the recorded peaks.
class TonePlayer {
public:
    bool Start(const std::wstring& deviceId, std::wstring& info) {
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> en;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return false;
        if (FAILED(en->GetDevice(deviceId.c_str(), &dev_))) return false;
        if (FAILED(dev_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client_.GetAddressOf())))) return false;
        WAVEFORMATEX* mix = nullptr;
        if (FAILED(client_->GetMixFormat(&mix))) return false;
        channels_ = mix->nChannels;
        rate_ = mix->nSamplesPerSec;
        const bool isFloat = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                             (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                              reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
        HRESULT hr = isFloat && mix->wBitsPerSample == 32 ? client_->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1'000'000, 0, mix, nullptr) : E_FAIL;
        CoTaskMemFree(mix);
        if (FAILED(hr) || FAILED(client_->GetService(IID_PPV_ARGS(&render_)))) return false;
        client_->GetBufferSize(&bufferFrames_);
        info = L"tone: " + std::to_wstring(channels_) + L" ch @ " + std::to_wstring(rate_) + L" Hz";
        client_->Start();
        thread_ = std::thread([this] { Run(); });
        return true;
    }
    void Stop() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        if (client_) client_->Stop();
    }
    ~TonePlayer() { Stop(); }

private:
    void Run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (!stop_) {
            UINT32 padding = 0;
            client_->GetCurrentPadding(&padding);
            const UINT32 frames = bufferFrames_ - padding;
            BYTE* data = nullptr;
            if (frames && SUCCEEDED(render_->GetBuffer(frames, &data))) {
                float* out = reinterpret_cast<float*>(data);
                for (UINT32 f = 0; f < frames; ++f, ++pos_) {
                    const float v = std::sin(2.0f * 3.14159265f * 440.0f * pos_ / rate_);
                    for (UINT32 c = 0; c < channels_; ++c) out[f * channels_ + c] = v * 0.1f * (c + 1);
                }
                render_->ReleaseBuffer(frames, 0);
            }
            Sleep(10);
        }
        CoUninitialize();
    }
    Microsoft::WRL::ComPtr<IMMDevice> dev_;
    Microsoft::WRL::ComPtr<IAudioClient> client_;
    Microsoft::WRL::ComPtr<IAudioRenderClient> render_;
    UINT32 channels_ = 0, rate_ = 48000, bufferFrames_ = 0;
    uint64_t pos_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

std::vector<std::wstring> Split(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out;
    size_t start = 0;
    while (start <= s.size()) {
        const size_t e = s.find(sep, start);
        out.push_back(s.substr(start, e == std::wstring::npos ? std::wstring::npos : e - start));
        if (e == std::wstring::npos) break;
        start = e + 1;
    }
    return out;
}

} // namespace

int RunSelfTest(int argc, wchar_t** argv) {
    const std::wstring log = argv[2];
    _wremove(log.c_str());
    std::map<std::wstring, std::wstring> kv;
    for (int i = 3; i < argc; ++i) {
        std::wstring a = argv[i];
        const size_t eq = a.find(L'=');
        if (eq != std::wstring::npos) kv[Lower(a.substr(0, eq))] = a.substr(eq + 1);
    }
    auto num = [&](const wchar_t* k, int def) { auto it = kv.find(k); return it == kv.end() ? def : _wtoi(it->second.c_str()); };
    auto raw = [&](const wchar_t* k) { auto it = kv.find(k); return it == kv.end() ? std::wstring() : it->second; };
    auto str = [&](const wchar_t* k) { return Lower(raw(k)); };

    if (kv.count(L"vklayer")) {   // vklayer=1|0: registers / removes the Vulkan game-capture layer and exits
        std::wstring err;
        const bool ok = SetVulkanLayerRegistered(num(L"vklayer", 0) != 0, &err);
        AppendLog(log, L"vklayer=" + std::wstring(ok ? L"ok" : L"fail ") + err + L"\n");
        return ok ? 0 : 1;
    }
    if (num(L"pawnhelper", 0)) {   // full path: elevated helper (UAC) + shared memory, read for a few seconds
        pawn::Start();
        PawnReading r;
        bool got = false;
        for (int i = 0; i < 120 && !got; ++i) {   // up to 60 s for the UAC prompt
            Sleep(500);
            const pawn::State st = pawn::GetState();
            if (st == pawn::State::Failed) break;
            got = st == pawn::State::Running && pawn::Read(r);
        }
        if (!got) {
            AppendLog(log, L"pawnhelper=fail " + pawn::LastError() + L"\n");
            pawn::Stop();
            return 1;
        }
        for (int i = 0; i < 3; ++i) {
            Sleep(1000);
            pawn::Read(r);
            AppendLog(log, L"pawnhelper=ok pkgTemp=" + std::to_wstring(r.packageTempC) + L" pkgW=" + std::to_wstring(r.packageWatts) +
                               L" cores=" + std::to_wstring(r.coreTempC.size()) + L"\n");
        }
        SensorReader sr;
        sr.Poll();
        Sleep(600);
        const SensorSnapshot ss = sr.Poll();
        AppendLog(log, L"sensors source=" + ss.externalSource + L" cpuTemp=" + std::to_wstring(ss.cpuTempC) + L" cpuW=" +
                           std::to_wstring(ss.cpuWatts) + L" core0=" + std::to_wstring(ss.cores.empty() ? -1.0f : ss.cores[0].tempC) + L"\n");
        pawn::Stop();
        return 0;
    }
    if (num(L"pawnio", 0)) {   // PawnIO sensors in this process (must run elevated), then exit
        PawnReading r;
        std::wstring err;
        if (!pawn::ReadOnce(r, err)) {
            AppendLog(log, L"pawnio=fail " + err + L"\n");
            return 1;
        }
        std::wstring line = L"pawnio=ok vendor=" + r.vendor + L" pkgTemp=" + std::to_wstring(r.packageTempC) + L" tjMax=" +
                            std::to_wstring(r.tjMaxC) + L" pkgW=" + std::to_wstring(r.packageWatts) + L" coresW=" + std::to_wstring(r.coresWatts) +
                            L"\ncores=";
        for (float t : r.coreTempC) line += std::to_wstring(static_cast<int>(t)) + L" ";
        line += L"\nccds=";
        for (float t : r.ccdTempC) line += std::to_wstring(static_cast<int>(t)) + L" ";
        AppendLog(log, line + L"\n");
        return 0;
    }

    HwCaps hw;
    DetectHardware(hw);
    const auto probeStart = std::chrono::steady_clock::now();
    ProbeEncoders(hw);
    AppendLog(log, L"probeMs=" + std::to_wstring(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - probeStart).count()) + L"\n");
    for (const auto& gpu : hw.gpus) AppendLog(log, L"GPU: " + gpu.name + L" [" + ToString(gpu.vendor) + L"]\n");
    const auto displays = ListDisplays();
    for (const auto& d : displays)
        AppendLog(log, L"Display: " + d.name + L" " + std::to_wstring(d.width) + L"x" + std::to_wstring(d.height) + L"@" +
                           std::to_wstring(d.refreshHz) + L"Hz on " + d.adapterName + L" hdr=" + (d.hdr ? L"on" : L"off") + L"\n");
    for (const auto& e : hw.encoders)
        AppendLog(log, L"Encoder: " + std::wstring(ShortName(e.codec)) + L" " + e.friendlyName +
                           (e.hardware ? L" (GPU " + std::to_wstring(e.gpuIndex) + L")" : L" (software)") +
                           (e.usable ? (e.tenBit ? L" ok 8+10-bit" : L" ok 8-bit") : L" UNUSABLE: " + e.probeError) + L"\n");

    if (num(L"benchiso", 0)) {   // the GUI's path: benchmark in a child process
        const BenchResult r = RunBenchmarkIsolated(static_cast<uint32_t>(num(L"display", 0)), nullptr);
        AppendLog(log, L"benchiso ok=" + std::to_wstring(r.ok) + L" encoders=" + std::to_wstring(r.encoders.size()) + L" key=" + r.rec.encoderKey +
                           L" kbps=" + std::to_wstring(r.rec.bitrateKbps) + L" known=" + std::to_wstring(hw.FindByKey(r.rec.encoderKey) != nullptr) + L"\n");
        for (const auto& n : r.rec.notes) AppendLog(log, L"note: " + n + L"\n");
        return r.ok ? 0 : 1;
    }
    if (num(L"bench", 0)) {   // first-start benchmark on display `display`, then exit
        const CpuTopology cpu = DetectCpu();
        AppendLog(log, L"cpu=" + cpu.name + L" arch=" + cpu.Arch() + L" cores=" + std::to_wstring(cpu.cores) + L" threads=" +
                           std::to_wstring(cpu.threads) + L" P=" + std::to_wstring(cpu.pCores) + L" E=" + std::to_wstring(cpu.eCores) +
                           L" l3groups=" + std::to_wstring(cpu.l3Groups) + L" x3d=" + std::to_wstring(cpu.x3d) + L" simd=" + cpu.Simd() + L"\n");
        AppendLog(log, L"tuning=" + ApplyCpuTuning(true, cpu) + L"\n");
        const uint32_t di = static_cast<uint32_t>(num(L"display", 0));
        const DisplayInfo d = di < displays.size() ? displays[di] : DisplayInfo{};
        AudioDeviceInfo out;
        for (const auto& a : ListAudioEndpoints(false))
            if (a.isDefault) out = a;
        const BenchResult r = RunBenchmark(hw, d, out, nullptr);
        AppendLog(log, L"mixMsamples=" + std::to_wstring(r.mixMsamples) + L" seconds=" + std::to_wstring(r.seconds) + L"\n");
        for (const auto& e : r.encoders)
            AppendLog(log, L"bench: " + std::wstring(ShortName(e.codec)) + L" " + e.name + L" " + std::to_wstring(e.width) + L"x" +
                               std::to_wstring(e.height) + L" fps=" + std::to_wstring(e.fps) + (e.zeroCopy ? L" zerocopy" : L"") +
                               (e.error.empty() ? L"" : L" err=" + e.error) + L"\n");
        AppendLog(log, L"rec: ok=" + std::to_wstring(r.ok) + L" key=" + r.rec.encoderKey + L" fps=" + std::to_wstring(r.rec.fps) + L" height=" +
                           std::to_wstring(r.rec.outputHeight) + L" kbps=" + std::to_wstring(r.rec.bitrateKbps) + L" 10bit=" +
                           std::to_wstring(r.rec.tenBit) + L"\n");
        for (const auto& n : r.rec.notes) AppendLog(log, L"note: " + n + L"\n");
        return r.ok ? 0 : 1;
    }

    const auto renders = ListAudioEndpoints(false);
    const auto captures = ListAudioEndpoints(true);
    if (num(L"listaudio", 0)) {
        for (const auto& d : renders) AppendLog(log, L"AudioOut: " + d.name + L" ch=" + std::to_wstring(d.channels) + (d.isDefault ? L" (default)" : L"") + L"\n");
        for (const auto& d : captures) AppendLog(log, L"AudioIn: " + d.name + L" ch=" + std::to_wstring(d.channels) + (d.isDefault ? L" (default)" : L"") + L"\n");
        for (const auto& a : ListAudioApps()) AppendLog(log, L"AudioApp: " + a.exe + L" pid=" + std::to_wstring(a.pid) + L" " + a.title + L"\n");
    }

    Settings s;
    s.outputDir = log.substr(0, log.find_last_of(L'\\'));
    const std::wstring codec = str(L"codec");
    s.codec = codec == L"h264" ? VideoCodec::H264 : codec == L"av1" ? VideoCodec::AV1 : VideoCodec::HEVC;
    s.fps = num(L"fps", 60);
    s.outputHeight = num(L"height", 0);
    s.tenBit = num(L"bits", 8) == 10;
    s.vsyncCapture = num(L"vsync", 1) != 0;
    s.duplicationCapture = num(L"dda", 0) != 0;
    s.gameCapture = num(L"game", 0) != 0;
    s.gameCaptureFrameGen = num(L"gamefg", 0) != 0;
    s.variableFps = num(L"vfr", 0) != 0;
    g_gameCaptureForcePush = num(L"gcpush", 0) != 0;
    s.hdr = num(L"hdrmode", 0) != 0;
    s.audioChannels = num(L"channels", 2);
    const std::wstring ac = str(L"acodec");
    s.audioCodec = ac == L"flac" ? AudioCodec::FLAC : ac == L"alac" ? AudioCodec::ALAC : ac == L"ac3" ? AudioCodec::AC3 : AudioCodec::AAC;
    s.ac3BitrateKbps = num(L"ac3kbps", 0);
    s.aacBitrateKbps = num(L"aackbps", 192);
    s.bitrateKbps = num(L"mbps", 30) * 1000;
    const std::wstring rc = str(L"rc");
    s.rateControl = rc == L"cbr" ? RateControl::CBR : rc == L"quality" ? RateControl::Quality : RateControl::VBR;
    if (str(L"aspect") == L"16:9") s.aspect = AspectMode::Ratio16x9;
    if (str(L"aspect") == L"9:16") s.aspect = AspectMode::Ratio9x16;
    if (str(L"aspect") == L"21:9") s.aspect = AspectMode::Ratio21x9;
    if (str(L"aspect") == L"32:9") s.aspect = AspectMode::Ratio32x9;
    if (str(L"aspect") == L"4:5") s.aspect = AspectMode::Ratio4x5;
    if (str(L"aspect") == L"3:2") s.aspect = AspectMode::Ratio3x2;
    s.monitorIndex = num(L"display", 0);
    s.overlayVideo = num(L"overlay", 0) != 0;
    // frame rate comparison: compare=grid|split|files  cfps=120,60,30,24 (2-4 rates)
    if (str(L"compare") == L"grid") s.compare = CompareLayout::Grid;
    if (str(L"compare") == L"split") s.compare = CompareLayout::Split;
    if (str(L"compare") == L"files") s.compare = CompareLayout::Files;
    if (s.compare != CompareLayout::Off) {
        const std::wstring list = str(L"cfps");
        uint32_t n = 0;
        for (size_t from = 0; from < list.size() && n < kMaxCompare;) {
            size_t end = list.find(L',', from);
            if (end == std::wstring::npos) end = list.size();
            s.compareFps[n++] = std::clamp<uint32_t>(static_cast<uint32_t>(_wtoi(list.substr(from, end - from).c_str())), 1, kMaxFps);
            from = end + 1;
        }
        if (n >= 2) s.compareCount = n;
    }
    if (const std::wstring l = str(L"lang"); !l.empty()) SetLang(l == L"en" ? Lang::En : Lang::Es);
    const std::wstring layout = str(L"layout");
    s.ov.layout = layout == L"compact" ? OverlayLayout::Compact : layout == L"minimal" ? OverlayLayout::Minimal : OverlayLayout::Full;
    s.ov.blur = num(L"ovblur", s.ov.blur);
    s.ov.opacity = num(L"ovopacity", s.ov.opacity);
    s.ov.scale = num(L"ovscale", s.ov.scale);
    s.ov.width = num(L"ovwidth", s.ov.width);
    s.ov.fontSize = num(L"ovfont", s.ov.fontSize);
    if (const std::wstring f = raw(L"ovfamily"); !f.empty()) { s.ov.font = f; std::replace(s.ov.font.begin(), s.ov.font.end(), L'_', L' '); }
    if (const std::wstring c = str(L"corner"); !c.empty())
        s.ov.place.corner = c == L"tr" ? OverlayCorner::TopRight : c == L"bl" ? OverlayCorner::BottomLeft : c == L"br" ? OverlayCorner::BottomRight
                                                                                                         : OverlayCorner::TopLeft;
    s.input.video = num(L"keys", 0) != 0;
    s.input.screen = num(L"keysscreen", 0) != 0;
    s.overlayScreen = num(L"onscreen", 0) != 0;
    const std::wstring cur = str(L"cursor");
    s.cursor = cur == L"hide" ? CursorMode::Hide : cur == L"highlight" ? CursorMode::Highlight : cur == L"clicks" ? CursorMode::ClicksOnly
                                                                                                                  : CursorMode::Show;
    const std::wstring fx = str(L"clickfx");
    s.clickEffect = fx == L"touch" ? ClickEffect::Touch : fx == L"ripple" ? ClickEffect::Ripple : ClickEffect::Rings;
    const std::wstring cont = str(L"container");
    s.container = cont == L"fmp4" ? Container::FragmentedMP4 : (cont == L"ps" || cont == L"mpg" || cont == L"ts") ? Container::MPEGPS : Container::MP4;
    const std::wstring tracks = str(L"tracks");
    s.audioTracks = tracks == L"both" ? AudioTracks::MixAndSources : tracks == L"sources" ? AudioTracks::Sources : AudioTracks::Mix;
    if (str(L"kind") == L"audio") s.recordKind = RecordKind::AudioOnly;
    if (str(L"kind") == L"videoonly") s.recordKind = RecordKind::VideoOnly;
    const std::wstring af = str(L"afile");
    s.audioFile = af == L"alac" ? AudioFileFormat::M4A_ALAC : af == L"flac" ? AudioFileFormat::FLAC : af == L"wav" ? AudioFileFormat::WAV
                : af == L"mp3" ? AudioFileFormat::MP3 : af == L"ac3" ? AudioFileFormat::AC3 : AudioFileFormat::M4A_AAC;
    s.screenshotPng = str(L"shotfmt") != L"jpg";

    // capture source
    if (str(L"mode") == L"window") {
        s.captureMode = CaptureMode::Window;
        const std::wstring target = raw(L"target");
        for (const auto& w : ListCaptureWindows())
            if (target.empty() || Contains(w.title, target) || Contains(w.exe, target)) {
                s.windowExe = w.exe;
                s.windowTitle = w.title;
                break;
            }
        AppendLog(log, L"window=" + s.windowExe + L" \"" + s.windowTitle + L"\"\n");
        if (s.windowExe.empty()) { AppendLog(log, L"start=FAILED: no window matching '" + target + L"'\n"); return 2; }
    }

    // audio sources
    s.audioSources.clear();
    if (num(L"audio", 1)) {
        const std::wstring spec = raw(L"src");
        if (spec.empty()) s.audioSources.push_back({AudioSourceKind::Output, L""});
        for (const auto& item : spec.empty() ? std::vector<std::wstring>{} : Split(spec, L',')) {
            const size_t colon = item.find(L':');
            const std::wstring kind = Lower(item.substr(0, colon));
            const std::wstring rawArg = colon == std::wstring::npos ? L"" : item.substr(colon + 1);
            std::wstring arg = rawArg;
            std::replace(arg.begin(), arg.end(), L'_', L' ');   // device names: "_" stands for a space
            AudioSourceConfig c;
            c.kind = kind == L"in" ? AudioSourceKind::Input : kind == L"app" ? AudioSourceKind::App : AudioSourceKind::Output;
            if (c.kind == AudioSourceKind::App) {
                c.deviceId = rawArg;
            } else if (!arg.empty()) {
                const auto& list = c.kind == AudioSourceKind::Input ? captures : renders;
                for (const auto& d : list)
                    if (Contains(d.name, arg)) { c.deviceId = d.id; break; }
                if (c.deviceId.empty()) { AppendLog(log, L"start=FAILED: no audio device matching '" + arg + L"'\n"); return 2; }
            }
            s.audioSources.push_back(c);
        }
        if (num(L"mic", 0)) s.audioSources.push_back({AudioSourceKind::Input, L""});
    }

    const std::wstring want = str(L"encoder");
    if (!want.empty()) {
        for (auto* e : hw.ForCodec(s.codec, true))
            if (Lower(e->friendlyName).find(want) != std::wstring::npos) {
                s.encoderKey = e->Key();
                s.encoderMode = e->hardware ? EncoderMode::Hardware : EncoderMode::Software;
                break;
            }
        if (s.encoderKey.empty()) { AppendLog(log, L"start=FAILED: no encoder matching '" + want + L"'\n"); return 2; }
    }

    Telemetry tel;
    const bool wantTelemetry = s.overlayVideo || num(L"sensors", 0);
    if (wantTelemetry) {
        const uint32_t di = std::min<uint32_t>(s.monitorIndex, displays.empty() ? 0 : static_cast<uint32_t>(displays.size() - 1));
        if (!displays.empty())
            tel.SetGpu(displays[di].adapterLuid, displays[di].adapterName, displays[di].adapterVendor, displays[di].adapterVram);
        tel.Start();
    }

    TonePlayer tone;
    if (const std::wstring t = raw(L"tone"); !t.empty()) {
        std::wstring name = t;
        std::replace(name.begin(), name.end(), L'_', L' ');
        bool ok = false;
        std::wstring info;
        for (const auto& d : renders)
            if (Contains(d.name, name)) { ok = tone.Start(d.id, info); info = d.name + L" " + info; break; }
        AppendLog(log, ok ? L"AudioTone: " + info + L"\n" : L"AudioTone FAILED for '" + name + L"'\n");
        Sleep(300);
    }

    // export / extract from an existing file
    if (const std::wstring in = raw(L"export"); !in.empty()) {
        ExportRequest q;
        q.input = in;
        std::replace(q.input.begin(), q.input.end(), L'|', L' ');   // "|" stands for a space in the path
        const std::wstring what = str(L"what");
        q.what = what == L"channels" ? ExportWhat::AudioChannels : what == L"video" ? ExportWhat::VideoOnly
               : what == L"videoac3" ? ExportWhat::VideoWithAc3 : what == L"gif" ? ExportWhat::Gif : ExportWhat::AudioTracks;
        if (q.what == ExportWhat::Gif) {   // gifh= giffps= gifspeed= gifcolors= gifdither=none|fs|ordered gifpal=global|frame giftol= gifloops= gifmax= gifstart= giflen=
            GifOptions& gf = q.gif;
            gf.height = num(L"gifh", gf.height);
            gf.fps = num(L"giffps", gf.fps);
            gf.speed = num(L"gifspeed", gf.speed);
            gf.colors = num(L"gifcolors", gf.colors);
            const std::wstring d = str(L"gifdither");
            if (!d.empty()) gf.dither = d == L"none" ? GifDither::None : d == L"ordered" ? GifDither::Ordered : GifDither::FloydSteinberg;
            if (str(L"gifpal") == L"frame") gf.palette = GifPalette::PerFrame;
            gf.tolerance = num(L"giftol", gf.tolerance);
            gf.loops = num(L"gifloops", gf.loops);
            gf.maxFrames = num(L"gifmax", gf.maxFrames);
            q.gifStart = num(L"gifstart", 0) / 10.0;   // tenths of a second
            q.gifLength = num(L"giflen", 0) / 10.0;
        }
        q.format = s.audioFile == AudioFileFormat::M4A_AAC && str(L"afile").empty() ? AudioFileFormat::WAV : s.audioFile;
        q.ac3Kbps = num(L"ac3kbps", 0);
        const std::wstring ab = str(L"ac3backend");
        q.ac3Backend = ab == L"aften" ? Ac3Backend::Aften : ab == L"windows" ? Ac3Backend::Windows : Ac3Backend::Auto;
        const ExportResult er = ExportMedia(q);
        AppendLog(log, er.ok ? L"start=ok\n" : L"start=FAILED: " + er.error + L"\n");
        if (!er.note.empty()) AppendLog(log, L"note: " + er.note + L"\n");
        for (const auto& f : er.files) AppendLog(log, L"exported=" + f + L"\n");
        return er.ok ? 0 : 1;
    }

    // standalone screenshot (no recording)
    if (num(L"screenshot", 0)) {
        std::wstring file, serr;
        const bool ok = TakeScreenshot(s, file, serr);
        AppendLog(log, ok ? L"start=ok\nfile=" + file + L"\nfinal=screenshot saved\n" : L"start=FAILED: " + serr + L"\n");
        return ok ? 0 : 1;
    }

    Recorder rec;
    rec.forceHdrOutput = num(L"hdr", 0) != 0;
    rec.forceFp16Capture = num(L"fp16", 0) != 0;
    std::wstring err;
    const bool started = rec.Start(s, hw, wantTelemetry ? &tel : nullptr, err);
    AppendLog(log, std::wstring(L"start=") + (started ? L"ok" : L"FAILED: " + err) + L"\n");
    if (!started) return 1;

    // on-screen panels (normally excluded from capture; OPENREC_CAPTURE_OWN_UI=1 shows them in the video)
    OverlayWindow ovWin;
    InputOverlayWindow inWin;
    RECT area{0, 0, 1920, 1080};
    if (s.monitorIndex < displays.size()) area = displays[s.monitorIndex].rect;
    if (s.overlayScreen) {
        std::wstring e;
        if (!ovWin.Create(GetModuleHandleW(nullptr), e)) AppendLog(log, L"overlay window FAILED: " + e + L"\n");
    }
    if (s.input.screen) {
        std::wstring e;
        if (!inWin.Create(GetModuleHandleW(nullptr), e)) AppendLog(log, L"keys window FAILED: " + e + L"\n");
        else InputMonitor::Acquire();
    }

    // scripted key / mouse activity for the keys panel and the click rings (no system input is sent)
    const bool demoInput = num(L"inputdemo", 0) != 0;
    POINT cursorPos{};
    GetCursorPos(&cursorPos);
    auto demoStep = [&](int i) {
        switch (i % 20) {
            case 2: InputMonitor::InjectKey(VK_LCONTROL, true); break;
            case 3: InputMonitor::InjectKey(VK_LSHIFT, true); break;
            case 4: InputMonitor::InjectKey('S', true); break;
            case 5: InputMonitor::InjectKey('S', false); InputMonitor::InjectKey(VK_LSHIFT, false); InputMonitor::InjectKey(VK_LCONTROL, false); break;
            case 7: InputMonitor::InjectButton(0, true, cursorPos); break;
            case 8: InputMonitor::InjectButton(0, false, cursorPos); break;
            case 9: for (UINT k : {UINT('H'), UINT('O'), UINT('L'), UINT('A')}) { InputMonitor::InjectKey(k, true); InputMonitor::InjectKey(k, false); } break;
            case 11: InputMonitor::InjectWheel(1); break;
            case 13: InputMonitor::InjectButton(1, true, POINT{cursorPos.x + 80, cursorPos.y + 40}); break;
            case 14: InputMonitor::InjectButton(1, false, POINT{cursorPos.x + 80, cursorPos.y + 40}); break;
            case 15: InputMonitor::InjectKey(VK_MENU, true); InputMonitor::InjectKey(VK_TAB, true); break;
            case 16: InputMonitor::InjectKey(VK_TAB, false); InputMonitor::InjectKey(VK_MENU, false); break;
            default: break;
        }
    };

    // Peak level per source and channel over the whole run (proves every channel carries signal).
    const size_t nsrc = s.audioSources.size();
    std::vector<std::array<float, kMaxChannels>> peaks(nsrc);
    const int seconds = num(L"seconds", 3);
    const int shotAt = num(L"shot", 0) ? seconds * 5 : -1;
    for (int i = 0; i < seconds * 10 && rec.IsRecording(); ++i) {
        Sleep(100);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (demoInput) demoStep(i);
        if (i == shotAt) rec.RequestScreenshot();
        if (ovWin.Hwnd()) ovWin.Show(tel.Snapshot(), area, s.ov);
        if (inWin.Hwnd()) inWin.Show(InputMonitor::Snapshot(s.input.combosOnly, s.input.fadeMs), area, s.input, s.ov);
        if (i == 10 && ovWin.Hwnd()) {   // click-through check: the point under the panel must not hit it
            RECT wr;
            GetWindowRect(ovWin.Hwnd(), &wr);
            const POINT c{(wr.left + wr.right) / 2, (wr.top + wr.bottom) / 2};
            const HWND hit = WindowFromPoint(c);
            AppendLog(log, std::wstring(L"overlayWindow rect=") + std::to_wstring(wr.right - wr.left) + L"x" + std::to_wstring(wr.bottom - wr.top) +
                               L" clickThrough=" + (hit == ovWin.Hwnd() ? L"NO" : L"yes") + L"\n");
        }
        if (AudioMixer* m = rec.Mixer())
            for (size_t k = 0; k < nsrc && k < m->SourceCount(); ++k) {
                const auto p = m->TakeSourcePeaks(k);
                for (size_t c = 0; c < kMaxChannels; ++c) peaks[k][c] = std::max(peaks[k][c], p[c]);
            }
    }
    if (inWin.Hwnd()) {
        inWin.Destroy();
        InputMonitor::Release();
    }
    ovWin.Destroy();
    if (shotAt >= 0) {
        std::wstring shot;
        for (int i = 0; i < 50 && (shot = rec.TakeScreenshotResult()).empty(); ++i) Sleep(100);
        AppendLog(log, L"screenshot=" + shot + L"\n");
    }
    AppendLog(log, L"capture=" + rec.CaptureNote() + L"\n");
    AppendLog(log, L"status=" + rec.LastStatus() + L"\n");
    for (size_t k = 0; k < nsrc; ++k) {
        std::wstring line = L"source" + std::to_wstring(k) + L" peaks(dBFS):";
        for (uint32_t c = 0; c < s.audioChannels; ++c) {
            wchar_t b[48];
            const float v = peaks[k][c];
            swprintf(b, 48, L" %S=%.1f", ChannelName(s.audioChannels, c), v > 1e-6f ? 20.0f * std::log10(v) : -120.0f);
            line += b;
        }
        AppendLog(log, line + L"\n");
    }
    if (wantTelemetry) {
        const OverlayData d = tel.Snapshot();
        wchar_t line[1024];
        swprintf(line, 1024,
                 L"telemetry etw=%s frames valid=%d fromApp=%d app=%s api=%s fps=%.1f ms=%.2f low1=%.1f\n"
                 L"sensors src=%s cpu=%s use=%.0f mhz=%.0f W=%.1f T=%.1f | gpu=%s use=%.0f mhz=%.0f W=%.1f T=%.1f vram=%llu/%llu MB | ram=%llu/%llu MB cores=%zu\n",
                 tel.EtwStatus().empty() ? L"ok" : tel.EtwStatus().c_str(), d.frames.valid, d.frames.fromApp, d.frames.app.c_str(),
                 d.frames.api.c_str(),
                 d.frames.fps, d.frames.frameMs, d.frames.low1, d.sensors.externalSource.empty() ? L"none" : d.sensors.externalSource.c_str(),
                 d.sensors.cpuName.c_str(), d.sensors.cpuUsage, d.sensors.cpuMhz, d.sensors.cpuWatts, d.sensors.cpuTempC,
                 d.sensors.gpuName.c_str(), d.sensors.gpuUsage, d.sensors.gpuMhz, d.sensors.gpuWatts, d.sensors.gpuTempC,
                 (unsigned long long)(d.sensors.vramUsed >> 20), (unsigned long long)(d.sensors.vramTotal >> 20),
                 (unsigned long long)(d.sensors.ramUsed >> 20), (unsigned long long)(d.sensors.ramTotal >> 20), d.sensors.cores.size());
        AppendLog(log, line);
        std::wstring cores = L"cores:";
        for (const auto& c : d.sensors.cores) {
            wchar_t b[64];
            swprintf(b, 64, L" %s=%.0f%%/%.0fC", c.label.c_str(), c.usage, c.tempC);
            cores += b;
        }
        AppendLog(log, cores + L"\n");
    }
    rec.Stop();
    tel.Stop();
    const RecorderStats st = rec.Stats();
    wchar_t line[512];
    swprintf(line, 512, L"source=%s\nencoder=%s\npath=%s\nsize=%ux%u fps=%s tenBit=%d hdr10=%d audioCh=%u\n"
                        L"encoded=%llu muxed=%llu dropped=%llu expected=%d avgMs=%.2f maxMs=%.2f syncedHz=%.2f vfr=%d\n",
             st.source.c_str(), st.encoder.c_str(), ToString(st.path), st.width, st.height, FromUtf8(RateText(st.fps)).c_str(), st.tenBit, st.hdr10, st.audioChannels,
             st.framesEncoded, st.framesMuxed, st.framesDropped, seconds * (int)st.fps, st.avgFrameMs, st.maxFrameMs, st.syncedHz, st.variableFps ? 1 : 0);
    AppendLog(log, line);
    AppendLog(log, std::wstring(L"displayWgc=") + (DisplayWgcSupported() ? L"1" : L"0") + L"\n");
    AppendLog(log, L"file=" + rec.CurrentFile() + L"\nfinal=" + rec.LastStatus() + L"\n");
    return (st.framesMuxed > 0 || s.recordKind == RecordKind::AudioOnly) ? 0 : 3;
}
