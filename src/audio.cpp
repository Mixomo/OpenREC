#include "i18n.h"
#include "audio.h"

#include <windows.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <tlhelp32.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>

using Microsoft::WRL::ComPtr;

namespace {

// COM must be initialised on every thread that uses it; this scope does it for a worker thread.
struct ComScope {
    bool initialised;
    ComScope() : initialised(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {}
    ~ComScope() { if (initialised) CoUninitialize(); }
};

std::wstring FriendlyName(IMMDevice* dev) {
    ComPtr<IPropertyStore> props;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, &props))) return L"(unknown)";
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring name = L"(unknown)";
    if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) name = v.pwszVal;
    PropVariantClear(&v);
    return name;
}

std::wstring ExeOf(DWORD pid) {
    std::wstring exe;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, path, &n)) {
            exe = path;
            exe = exe.substr(exe.find_last_of(L'\\') + 1);
        }
        CloseHandle(h);
    }
    return exe;
}

bool SameExe(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

void StoreMax(std::atomic<float>& slot, float v) {
    float cur = slot.load(std::memory_order_relaxed);
    while (v > cur && !slot.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
}

// Completion handler for ActivateAudioInterfaceAsync (must be agile: FtmBase).
class ActivationHandler
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Microsoft::WRL::FtmBase,
                                          IActivateAudioInterfaceCompletionHandler> {
public:
    ActivationHandler() { done = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~ActivationHandler() override { if (done) CloseHandle(done); }
    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* op) override {
        ComPtr<IUnknown> unk;
        HRESULT act = E_FAIL;
        if (SUCCEEDED(op->GetActivateResult(&act, &unk)) && SUCCEEDED(act)) unk.As(&client);
        result = act;
        SetEvent(done);
        return S_OK;
    }
    HANDLE done = nullptr;
    HRESULT result = E_FAIL;
    ComPtr<IAudioClient> client;
};

// Audio client that captures one process tree (Windows 10 2004+).
HRESULT ActivateProcessLoopback(DWORD pid, ComPtr<IAudioClient>& client) {
    AUDIOCLIENT_ACTIVATION_PARAMS ap{};
    ap.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    ap.ProcessLoopbackParams.TargetProcessId = pid;
    ap.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT pv{};
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof(ap);
    pv.blob.pBlobData = reinterpret_cast<BYTE*>(&ap);
    auto handler = Microsoft::WRL::Make<ActivationHandler>();
    ComPtr<IActivateAudioInterfaceAsyncOperation> op;
    HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv,
                                             handler.Get(), &op);
    if (FAILED(hr)) return hr;
    if (WaitForSingleObject(handler->done, 5000) != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    if (FAILED(handler->result)) return handler->result;
    client = handler->client;
    return client ? S_OK : E_NOINTERFACE;
}

WAVEFORMATEXTENSIBLE FloatFormat(uint32_t channels) {
    WAVEFORMATEXTENSIBLE fmt{};
    fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt.Format.nChannels = static_cast<WORD>(channels);
    fmt.Format.nSamplesPerSec = AudioSource::kRate;
    fmt.Format.wBitsPerSample = 32;
    fmt.Format.nBlockAlign = static_cast<WORD>(channels * 4);
    fmt.Format.nAvgBytesPerSec = AudioSource::kRate * fmt.Format.nBlockAlign;
    fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    fmt.Samples.wValidBitsPerSample = 32;
    fmt.dwChannelMask = ChannelMask(channels);
    fmt.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return fmt;
}

} // namespace

float DbToGain(float db) { return db <= -60.0f ? 0.0f : std::pow(10.0f, db / 20.0f); }

uint32_t ChannelMask(uint32_t channels) {
    switch (channels) {
        case 1: return KSAUDIO_SPEAKER_MONO;
        case 6: return KSAUDIO_SPEAKER_5POINT1;           // FL FR FC LFE BL BR
        case 8: return KSAUDIO_SPEAKER_7POINT1_SURROUND;  // FL FR FC LFE BL BR SL SR
        default: return KSAUDIO_SPEAKER_STEREO;
    }
}

const char* ChannelName(uint32_t channels, uint32_t i) {
    static const char* names[] = {"L", "R", "C", "LFE", "BL", "BR", "SL", "SR"};
    if (channels == 1) return "M";
    return i < 8 ? names[i] : "?";
}

std::vector<AudioDeviceInfo> ListAudioEndpoints(bool capture) {
    std::vector<AudioDeviceInfo> out;
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return out;
    std::wstring defId;
    ComPtr<IMMDevice> def;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(capture ? eCapture : eRender, eConsole, &def))) {
        LPWSTR id = nullptr;
        if (SUCCEEDED(def->GetId(&id))) { defId = id; CoTaskMemFree(id); }
    }
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(capture ? eCapture : eRender, DEVICE_STATE_ACTIVE, &col))) return out;
    UINT n = 0;
    col->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(col->Item(i, &dev))) continue;
        AudioDeviceInfo info;
        LPWSTR id = nullptr;
        if (SUCCEEDED(dev->GetId(&id))) { info.id = id; CoTaskMemFree(id); }
        info.name = FriendlyName(dev.Get());
        info.isDefault = info.id == defId;
        ComPtr<IAudioClient> client;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
            WAVEFORMATEX* mix = nullptr;
            if (SUCCEEDED(client->GetMixFormat(&mix))) { info.channels = mix->nChannels; CoTaskMemFree(mix); }
        }
        out.push_back(info);
    }
    return out;
}

std::vector<AudioAppInfo> ListAudioApps() {
    std::vector<AudioAppInfo> out;
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return out;
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) return out;
    UINT n = 0;
    col->GetCount(&n);
    const DWORD self = GetCurrentProcessId();
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> dev;
        ComPtr<IAudioSessionManager2> mgr;
        ComPtr<IAudioSessionEnumerator> sessions;
        if (FAILED(col->Item(i, &dev)) || FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &mgr)) ||
            FAILED(mgr->GetSessionEnumerator(&sessions)))
            continue;
        int count = 0;
        sessions->GetCount(&count);
        for (int k = 0; k < count; ++k) {
            ComPtr<IAudioSessionControl> ctl;
            ComPtr<IAudioSessionControl2> ctl2;
            if (FAILED(sessions->GetSession(k, &ctl)) || FAILED(ctl.As(&ctl2))) continue;
            if (ctl2->IsSystemSoundsSession() == S_OK) continue;
            DWORD pid = 0;
            ctl2->GetProcessId(&pid);
            if (!pid || pid == self) continue;
            AudioAppInfo app;
            app.pid = pid;
            app.exe = ExeOf(pid);
            if (app.exe.empty()) continue;
            LPWSTR dn = nullptr;
            if (SUCCEEDED(ctl->GetDisplayName(&dn)) && dn) {
                if (dn[0] != L'@') app.title = dn;   // "@%SystemRoot%..." resource strings are not useful
                CoTaskMemFree(dn);
            }
            if (std::none_of(out.begin(), out.end(), [&](const AudioAppInfo& a) { return SameExe(a.exe, app.exe); }))
                out.push_back(app);
        }
    }
    std::sort(out.begin(), out.end(), [](const AudioAppInfo& a, const AudioAppInfo& b) { return _wcsicmp(a.exe.c_str(), b.exe.c_str()) < 0; });
    return out;
}

bool AudioSource::Start(const AudioSourceConfig& cfg, uint32_t channels, uint32_t targetPid, std::wstring& error) {
    Stop();
    channels_ = std::clamp<uint32_t>(channels, 1, kMaxChannels);
    SetGain(cfg.gainDb, cfg.muted);
    label = cfg.kind == AudioSourceKind::App ? (cfg.deviceId.empty() ? L"App" : cfg.deviceId) : cfg.deviceId;
    ComPtr<IAudioClient> client;
    HRESULT hr = S_OK;
    DWORD flags = 0;

    if (cfg.kind == AudioSourceKind::App) {
        DWORD pid = targetPid;
        if (!cfg.deviceId.empty()) {
            pid = 0;
            for (const auto& a : ListAudioApps())
                if (SameExe(a.exe, cfg.deviceId)) { pid = a.pid; break; }
            if (!pid) {   // not playing yet: any running process with that name (capture starts when it plays)
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
                PROCESSENTRY32W pe{sizeof(pe)};
                if (snap != INVALID_HANDLE_VALUE) {
                    for (BOOL ok = Process32FirstW(snap, &pe); ok && !pid; ok = Process32NextW(snap, &pe))
                        if (SameExe(pe.szExeFile, cfg.deviceId)) pid = pe.th32ProcessID;
                    CloseHandle(snap);
                }
            }
        }
        if (!pid) {
            error = cfg.deviceId.empty() ? trw(L"no hay ventana capturada de la que tomar el audio", L"no captured window to take the audio from") : cfg.deviceId + trw(L" no se está ejecutando", L" is not running");
            return false;
        }
        label = cfg.deviceId.empty() ? L"App" : cfg.deviceId;
        hr = ActivateProcessLoopback(pid, client);
        if (FAILED(hr)) {
            wchar_t b[16];
            swprintf(b, 16, L"0x%08X", static_cast<unsigned>(hr));
            error = trw(L"falló la captura de audio de la aplicación ", L"application audio capture failed ") + std::wstring(b) + trw(L" (necesita Windows 10 2004 o posterior)", L" (needs Windows 10 2004 or later)");
            return false;
        }
        inChannels_ = 2;   // process loopback is delivered as stereo
        flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM;
    } else {
        ComPtr<IMMDeviceEnumerator> en;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) {
            error = trw(L"No hay enumerador de dispositivos de audio", L"No audio device enumerator");
            return false;
        }
        const bool loopback = cfg.kind == AudioSourceKind::Output;
        ComPtr<IMMDevice> dev;
        hr = cfg.deviceId.empty() ? en->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eConsole, &dev)
                                  : en->GetDevice(cfg.deviceId.c_str(), &dev);
        if (FAILED(hr)) { error = trw(L"No se encontró el dispositivo de audio", L"Audio device not found"); return false; }
        label = FriendlyName(dev.Get());
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
            error = trw(L"No se pudo activar el cliente de audio", L"Could not activate audio client");
            return false;
        }
        inChannels_ = channels_;
        flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (loopback) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    }

    WAVEFORMATEXTENSIBLE fmt = FloatFormat(inChannels_);
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 2'000'000, 0, &fmt.Format, nullptr);
    if (FAILED(hr) && cfg.kind == AudioSourceKind::App) {
        flags &= ~AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 2'000'000, 0, &fmt.Format, nullptr);
    }
    if (FAILED(hr)) {
        error = trw(L"El dispositivo de audio rechazó 48 kHz ", L"Audio device rejected 48 kHz ") + std::to_wstring(inChannels_) + L"-channel capture";
        return false;
    }
    ComPtr<IAudioCaptureClient> capture;
    if (FAILED(client->GetService(IID_PPV_ARGS(&capture)))) {
        error = trw(L"El dispositivo de audio no tiene servicio de captura", L"No capture service on audio device");
        return false;
    }
    if (FAILED(client->Start())) {
        error = trw(L"No se pudo iniciar el dispositivo de audio", L"Could not start audio device");
        return false;
    }

    client_ = client.Detach();
    capture_ = capture.Detach();
    stop_ = false;
    running_ = true;
    thread_ = std::thread([this] { Run(); });
    return true;
}

void AudioSource::Run() {
    ComScope com;
    auto* capture = static_cast<IAudioCaptureClient*>(capture_);
    auto* client = static_cast<IAudioClient*>(client_);
    const size_t cap = static_cast<size_t>(kRate) * channels_ * 2;   // keep at most ~2 s queued
    std::vector<float> frame(channels_);
    while (!stop_) {
        UINT32 packet = 0;
        if (SUCCEEDED(capture->GetNextPacketSize(&packet)) && packet > 0) {
            while (packet > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                if (FAILED(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    const float* src = reinterpret_cast<const float*>(data);
                    const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                    if (inChannels_ == channels_) {
                        const size_t n = static_cast<size_t>(frames) * channels_;
                        if (silent) queue_.insert(queue_.end(), n, 0.0f);
                        else queue_.insert(queue_.end(), src, src + n);
                    } else {
                        // Stereo application audio into a wider layout: front left / right only.
                        for (UINT32 f = 0; f < frames; ++f) {
                            std::fill(frame.begin(), frame.end(), 0.0f);
                            for (uint32_t c = 0; c < std::min(inChannels_, channels_); ++c)
                                frame[c] = silent ? 0.0f : src[static_cast<size_t>(f) * inChannels_ + c];
                            if (channels_ == 1 && inChannels_ >= 2 && !silent)
                                frame[0] = 0.5f * (src[f * inChannels_] + src[f * inChannels_ + 1]);
                            queue_.insert(queue_.end(), frame.begin(), frame.end());
                        }
                    }
                    if (queue_.size() > cap) queue_.erase(queue_.begin(), queue_.begin() + (queue_.size() - cap));
                }
                capture->ReleaseBuffer(frames);
                if (FAILED(capture->GetNextPacketSize(&packet))) packet = 0;
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
    }
    client->Stop();
}

void AudioSource::Stop() {
    if (!running_) return;
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (capture_) static_cast<IAudioCaptureClient*>(capture_)->Release();
    if (client_) static_cast<IAudioClient*>(client_)->Release();
    capture_ = client_ = nullptr;
    running_ = false;
    Clear();
}

void AudioSource::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.clear();
    resync_ = true;
}

void AudioSource::SetGain(float db, bool muted) { gain_ = muted ? 0.0f : DbToGain(db); }

std::array<float, kMaxChannels> AudioSource::TakePeaks() {
    std::array<float, kMaxChannels> r{};
    for (size_t i = 0; i < kMaxChannels; ++i) r[i] = peaks_[i].exchange(0.0f, std::memory_order_relaxed);
    return r;
}

namespace {
// 4-point cubic Hermite (Catmull-Rom) between y1 and y2: flat enough up to ~15 kHz at any phase.
float Hermite(float y0, float y1, float y2, float y3, float t) {
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + y1;
}
} // namespace

void AudioSource::Read(std::vector<float>& out, size_t frames) {
    const size_t base = out.size();
    const size_t ch = channels_;
    out.resize(base + frames * ch, 0.0f);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t avail = queue_.size() / ch;
        size_t o = 0;   // output frames done
        if (resync_ && avail > 0) {
            // Line up so that kLatencyFrames stay queued after this read: lead-in silence when the
            // stream (re)started late, or drop the oldest audio when too much piled up.
            const size_t want = frames + kLatencyFrames;
            if (avail < want) {
                o = std::min(frames, want - avail);
            } else if (avail > want) {
                queue_.erase(queue_.begin(), queue_.begin() + (avail - want) * ch);
                avail = want;
            }
            resync_ = false;
            pos_ = 0;
            fillError_ = 0;
            prev_.fill(0.0f);
            for (size_t c = 0; c < ch; ++c) prev_[c] = queue_[c];
        }
        if (!resync_ && avail > 0) {
            // Device clock faster than ours: more queued than wanted, read slightly faster (and the
            // other way round). At most 0.3 %, nothing below 2 ms of error.
            double ratio = 1.0;
            if (std::fabs(fillError_) > 0.002) ratio = 1.0 + std::clamp(fillError_ * 0.1, -0.003, 0.003);
            auto at = [&](size_t i, size_t c) { return queue_[i * ch + c]; };
            for (; o < frames; ++o) {
                const size_t i = static_cast<size_t>(pos_);
                if (i + 2 >= avail) {   // ran dry: the rest is silence, line up again when data comes
                    resync_ = true;
                    break;
                }
                const float t = static_cast<float>(pos_ - static_cast<double>(i));
                float* dst = &out[base + o * ch];
                for (size_t c = 0; c < ch; ++c)
                    dst[c] = Hermite(i ? at(i - 1, c) : prev_[c], at(i, c), at(i + 1, c), at(i + 2, c), t);
                pos_ += ratio;
            }
            const size_t used = std::min(static_cast<size_t>(pos_), avail);
            if (used) {
                for (size_t c = 0; c < ch; ++c) prev_[c] = at(used - 1, c);
                queue_.erase(queue_.begin(), queue_.begin() + used * ch);
                pos_ -= static_cast<double>(used);
            }
            if (resync_) {
                queue_.clear();
                pos_ = 0;
            } else {
                const double queued = static_cast<double>(queue_.size() / ch) - pos_;
                if (queued > kLatencyFrames + kRate / 4) {   // a hitch left far too much: skip ahead
                    const size_t drop = static_cast<size_t>(queued) - kLatencyFrames;
                    queue_.erase(queue_.begin(), queue_.begin() + drop * ch);
                    fillError_ = 0;
                } else {
                    fillError_ += 0.02 * ((queued - kLatencyFrames) / kRate - fillError_);
                }
            }
        }
    }
    const float g = gain_;
    std::array<float, kMaxChannels> pk{};
    for (size_t i = base; i < out.size(); ++i) {
        float& v = out[i];
        v *= g;
        pk[(i - base) % ch] = std::max(pk[(i - base) % ch], std::fabs(v));
    }
    for (uint32_t c = 0; c < channels_; ++c) StoreMax(peaks_[c], pk[c]);
}

// ---- mixer ------------------------------------------------------------------------------------

void AudioMixer::Start(const std::vector<AudioSourceConfig>& sources, uint32_t channels, uint32_t targetPid,
                       std::vector<std::wstring>& errors) {
    Stop();
    channels_ = channels;
    for (const auto& cfg : sources) {
        auto src = std::make_unique<AudioSource>();
        std::wstring err;
        if (!src->Start(cfg, channels, targetPid, err)) errors.push_back(err);
        sources_.push_back(std::move(src));   // kept (silent) so indices match the settings
    }
}

void AudioMixer::Stop() {
    monitorStop_ = true;
    if (monitor_.joinable()) monitor_.join();
    monitorStop_ = false;
    for (auto& s : sources_) s->Stop();
    sources_.clear();
}

void AudioMixer::Clear() {
    for (auto& s : sources_) s->Clear();
}

void AudioMixer::Mix(std::vector<float>& out, size_t frames, std::vector<std::vector<float>>* perSource) {
    const size_t n = frames * channels_;
    out.assign(n, 0.0f);
    if (perSource) perSource->resize(sources_.size());
    for (size_t si = 0; si < sources_.size(); ++si) {
        auto& s = sources_[si];
        scratch_.clear();
        if (s->running()) s->Read(scratch_, frames);
        else scratch_.assign(n, 0.0f);
        for (size_t i = 0; i < n; ++i) out[i] += scratch_[i];
        if (perSource) {   // each source on its own track, clipped the same way as the mix
            auto& dst = (*perSource)[si];
            dst.resize(n);
            for (size_t i = 0; i < n; ++i) dst[i] = std::clamp(scratch_[i], -1.0f, 1.0f);
        }
    }
    std::array<float, kMaxChannels> pk{};
    for (size_t i = 0; i < n; ++i) {
        out[i] = std::clamp(out[i], -1.0f, 1.0f);
        pk[i % channels_] = std::max(pk[i % channels_], std::fabs(out[i]));
    }
    for (uint32_t c = 0; c < channels_; ++c) StoreMax(master_[c], pk[c]);
}

void AudioMixer::SetGain(size_t index, float db, bool muted) {
    if (index < sources_.size()) sources_[index]->SetGain(db, muted);
}

std::array<float, kMaxChannels> AudioMixer::TakeSourcePeaks(size_t index) {
    return index < sources_.size() ? sources_[index]->TakePeaks() : std::array<float, kMaxChannels>{};
}

std::array<float, kMaxChannels> AudioMixer::TakeMasterPeaks() {
    std::array<float, kMaxChannels> r{};
    for (size_t i = 0; i < kMaxChannels; ++i) r[i] = master_[i].exchange(0.0f, std::memory_order_relaxed);
    return r;
}

void AudioMixer::StartMonitor() {
    monitorStop_ = false;
    monitor_ = std::thread([this] {
        std::vector<float> buf;
        auto next = std::chrono::steady_clock::now();
        while (!monitorStop_) {
            next += std::chrono::milliseconds(10);
            Mix(buf, AudioSource::kRate / 100);
            std::this_thread::sleep_until(next);
        }
    });
}
