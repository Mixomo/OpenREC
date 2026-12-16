#include "ac3.h"

#include "config.h"

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

#ifdef OPENREC_HAVE_AFTEN
#include "aften-types.h"
#endif

using Microsoft::WRL::ComPtr;

namespace {

// CLSID_CMSDolbyDigitalEncMFT (msac3enc.dll), "Microsoft Dolby Digital Encoder MFT".
constexpr CLSID kDolbyEncoder = {0xAC3315C9, 0xF481, 0x45D7, {0x82, 0x6C, 0x0B, 0x40, 0x6C, 0x1F, 0x64, 0xB8}};
constexpr size_t kFrame = 1536;   // samples per channel in one AC-3 frame

uint32_t MaskFor(uint32_t ch) {
    switch (ch) {
        case 1: return SPEAKER_FRONT_CENTER;
        case 2: return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        case 3: return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER;
        case 4: return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
        case 5: return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
        default:
            return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER | SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT |
                   SPEAKER_BACK_RIGHT;
    }
}

// Valid AC-3 bitrates; the nearest one at or above the request.
uint32_t SnapKbps(uint32_t k) {
    static const uint32_t rates[] = {96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640};
    for (uint32_t r : rates)
        if (r >= k) return r;
    return 640;
}

}  // namespace

// ---------------------------------------------------------------- backends

struct Ac3Encoder::Impl {
    virtual ~Impl() = default;
    virtual bool Encode(const int16_t* pcm, size_t frames, std::vector<uint8_t>& out) = 0;
    virtual bool Finish(std::vector<uint8_t>& out) = 0;
    virtual const wchar_t* Name() const = 0;
};

namespace {

// Windows' Dolby Digital encoder, driven directly as an MFT.
struct MfImpl final : Ac3Encoder::Impl {
    ComPtr<IMFTransform> mft;
    uint32_t ch = 2, rate = 48000;
    LONGLONG time = 0;
    bool providesSamples = false;
    DWORD outSize = 0;

    // Fallback: take the encoder's own output type with our channels and rate (bitrate closest to the
    // request), then its matching 16-bit PCM input type. Some builds only accept their exact types.
    HRESULT Negotiate(uint32_t kbps) {
        ComPtr<IMFMediaType> best;
        uint32_t bestDiff = UINT32_MAX;
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> t;
            if (FAILED(mft->GetOutputAvailableType(0, i, &t))) break;
            if (MFGetAttributeUINT32(t.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0) != ch ||
                MFGetAttributeUINT32(t.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0) != rate)
                continue;
            const uint32_t k = MFGetAttributeUINT32(t.Get(), MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 0) * 8 / 1000;
            const uint32_t diff = k > kbps ? k - kbps : kbps - k;
            if (diff < bestDiff) { bestDiff = diff; best = t; }
        }
        if (!best) return MF_E_INVALIDMEDIATYPE;
        HRESULT hr = mft->SetOutputType(0, best.Get(), 0);
        if (FAILED(hr)) return hr;
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> t;
            if (FAILED(mft->GetInputAvailableType(0, i, &t))) break;
            if (MFGetAttributeUINT32(t.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0) == ch &&
                MFGetAttributeUINT32(t.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0) == rate &&
                MFGetAttributeUINT32(t.Get(), MF_MT_AUDIO_BITS_PER_SAMPLE, 0) == 16 &&
                SUCCEEDED(mft->SetInputType(0, t.Get(), 0))) {
                negotiatedKbps = MFGetAttributeUINT32(best.Get(), MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 0) * 8 / 1000;
                return S_OK;
            }
        }
        return MF_E_INVALIDMEDIATYPE;
    }
    uint32_t negotiatedKbps = 0;

    bool Open(uint32_t channels, uint32_t sampleRate, uint32_t kbps, std::wstring& error) {
        ch = channels;
        rate = sampleRate;
        HRESULT hr = CoCreateInstance(kDolbyEncoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft));
        if (FAILED(hr)) {
            error = trw(L"Windows no tiene el codificador Dolby Digital.", L"Windows has no Dolby Digital encoder.");
            return false;
        }
        ComPtr<IMFMediaType> in, out;
        MFCreateMediaType(&in);
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
        in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
        in->SetUINT32(MF_MT_AUDIO_CHANNEL_MASK, MaskFor(ch));
        in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, ch * 2);
        in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * ch * 2);
        in->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        MFCreateMediaType(&out);
        out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Dolby_AC3);
        out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
        out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
        out->SetUINT32(MF_MT_AUDIO_CHANNEL_MASK, MaskFor(ch));
        out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kbps * 1000 / 8);
        // The encoder documents "output type first"; try the other order too.
        hr = mft->SetOutputType(0, out.Get(), 0);
        if (SUCCEEDED(hr)) hr = mft->SetInputType(0, in.Get(), 0);
        if (FAILED(hr)) {
            hr = mft->SetInputType(0, in.Get(), 0);
            if (SUCCEEDED(hr)) hr = mft->SetOutputType(0, out.Get(), 0);
        }
        if (FAILED(hr)) hr = Negotiate(kbps);
        if (FAILED(hr) && ch > 2) {
            // Client editions of Windows ship the encoder with mono and stereo output types only.
            error = trw(L"El codificador Dolby Digital de Windows solo admite mono y estéreo en esta edición.",
                        L"Windows' Dolby Digital encoder only supports mono and stereo on this edition.");
            return false;
        }
        if (FAILED(hr)) {
            wchar_t b[160];
            swprintf(b, 160, L"%ls %u ch, %u Hz, %u kbit/s (0x%08X)",
                     trw(L"El codificador Dolby Digital de Windows no acepta", L"Windows' Dolby Digital encoder does not accept"), ch,
                     rate, kbps, static_cast<unsigned>(hr));
            error = b;
            return false;
        }
        MFT_OUTPUT_STREAM_INFO info{};
        mft->GetOutputStreamInfo(0, &info);
        providesSamples = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        outSize = std::max<DWORD>(info.cbSize, 3840 * 4);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }

    bool Drain(std::vector<uint8_t>& out) {
        for (;;) {
            MFT_OUTPUT_DATA_BUFFER ob{};
            ComPtr<IMFSample> s;
            if (!providesSamples) {
                ComPtr<IMFMediaBuffer> b;
                if (FAILED(MFCreateSample(&s)) || FAILED(MFCreateMemoryBuffer(outSize, &b))) return false;
                s->AddBuffer(b.Get());
                ob.pSample = s.Get();
            }
            DWORD status = 0;
            const HRESULT hr = mft->ProcessOutput(0, 1, &ob, &status);
            if (ob.pEvents) ob.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
            if (FAILED(hr)) return false;
            IMFSample* got = ob.pSample;
            ComPtr<IMFMediaBuffer> buf;
            if (got && SUCCEEDED(got->ConvertToContiguousBuffer(&buf))) {
                BYTE* p = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(buf->Lock(&p, nullptr, &len))) {
                    out.insert(out.end(), p, p + len);
                    buf->Unlock();
                }
            }
            if (providesSamples && got) got->Release();
        }
    }

    bool Encode(const int16_t* pcm, size_t frames, std::vector<uint8_t>& out) override {
        if (!frames) return true;
        const DWORD bytes = static_cast<DWORD>(frames * ch * 2);
        ComPtr<IMFMediaBuffer> b;
        ComPtr<IMFSample> s;
        if (FAILED(MFCreateMemoryBuffer(bytes, &b)) || FAILED(MFCreateSample(&s))) return false;
        BYTE* p = nullptr;
        b->Lock(&p, nullptr, nullptr);
        memcpy(p, pcm, bytes);
        b->Unlock();
        b->SetCurrentLength(bytes);
        s->AddBuffer(b.Get());
        s->SetSampleTime(time);
        const LONGLONG dur = static_cast<LONGLONG>(frames) * 10000000LL / rate;
        s->SetSampleDuration(dur);
        time += dur;
        HRESULT hr = mft->ProcessInput(0, s.Get(), 0);
        if (hr == MF_E_NOTACCEPTING) {
            if (!Drain(out)) return false;
            hr = mft->ProcessInput(0, s.Get(), 0);
        }
        return SUCCEEDED(hr) && Drain(out);
    }

    bool Finish(std::vector<uint8_t>& out) override {
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        const bool ok = Drain(out);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        return ok;
    }

    const wchar_t* Name() const override { return L"Windows (Dolby Digital Encoder MFT)"; }
};

#ifdef OPENREC_HAVE_AFTEN
// Aften, loaded from aften.dll next to OpenRec.exe (LGPL: a separate, replaceable library).
struct AftenApi {
    HMODULE dll = nullptr;
    void (*setDefaults)(AftenContext*) = nullptr;
    int (*init)(AftenContext*) = nullptr;
    int (*encodeFrame)(AftenContext*, unsigned char*, const void*) = nullptr;
    void (*close)(AftenContext*) = nullptr;
    int (*wavToAcmod)(int, unsigned, int*, int*) = nullptr;
    void (*remap)(void*, int, int, A52SampleFormat, int) = nullptr;

    bool Load() {
        if (dll) return true;
        dll = LoadLibraryExW((ExeDir() + L"\\aften.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!dll) return false;
        setDefaults = reinterpret_cast<decltype(setDefaults)>(GetProcAddress(dll, "aften_set_defaults"));
        init = reinterpret_cast<decltype(init)>(GetProcAddress(dll, "aften_encode_init"));
        encodeFrame = reinterpret_cast<decltype(encodeFrame)>(GetProcAddress(dll, "aften_encode_frame"));
        close = reinterpret_cast<decltype(close)>(GetProcAddress(dll, "aften_encode_close"));
        wavToAcmod = reinterpret_cast<decltype(wavToAcmod)>(GetProcAddress(dll, "aften_wav_channels_to_acmod"));
        remap = reinterpret_cast<decltype(remap)>(GetProcAddress(dll, "aften_remap_wav_to_a52"));
        if (!setDefaults || !init || !encodeFrame || !close || !wavToAcmod || !remap) {
            FreeLibrary(dll);
            dll = nullptr;
            return false;
        }
        return true;
    }
};
AftenApi g_aften;

struct AftenImpl final : Ac3Encoder::Impl {
    AftenContext ctx{};
    bool open = false;
    uint32_t ch = 2;
    std::vector<int16_t> pending;   // samples waiting for a whole 1536-sample frame
    std::vector<uint8_t> frameBuf = std::vector<uint8_t>(A52_MAX_CODED_FRAME_SIZE);

    ~AftenImpl() override {
        if (open) g_aften.close(&ctx);
    }

    bool Open(uint32_t channels, uint32_t rate, uint32_t kbps, std::wstring& error) {
        if (!g_aften.Load()) {
            error = trw(L"No se encuentra aften.dll junto a OpenREC.exe.", L"aften.dll was not found next to OpenREC.exe.");
            return false;
        }
        ch = channels;
        g_aften.setDefaults(&ctx);
        ctx.verbose = 0;
        ctx.channels = static_cast<int>(ch);
        ctx.samplerate = static_cast<int>(rate);
        ctx.sample_format = A52_SAMPLE_FMT_S16;
        ctx.params.encoding_mode = AFTEN_ENC_MODE_CBR;
        ctx.params.bitrate = static_cast<int>(kbps);
        if (g_aften.wavToAcmod(ctx.channels, MaskFor(ch), &ctx.acmod, &ctx.lfe) != 0 || g_aften.init(&ctx) != 0) {
            error = trw(L"Aften no acepta este formato de audio.", L"Aften does not accept this audio format.");
            return false;
        }
        open = true;
        return true;
    }

    bool EncodeFrame(const int16_t* frame, std::vector<uint8_t>& out) {
        const int n = g_aften.encodeFrame(&ctx, frameBuf.data(), frame);
        if (n < 0) return false;
        out.insert(out.end(), frameBuf.begin(), frameBuf.begin() + n);
        return true;
    }

    bool Encode(const int16_t* pcm, size_t frames, std::vector<uint8_t>& out) override {
        pending.insert(pending.end(), pcm, pcm + frames * ch);
        const size_t whole = kFrame * ch;
        size_t pos = 0;
        std::vector<int16_t> f(whole);
        for (; pending.size() - pos >= whole; pos += whole) {
            std::copy(pending.begin() + pos, pending.begin() + pos + whole, f.begin());
            g_aften.remap(f.data(), static_cast<int>(kFrame), static_cast<int>(ch), A52_SAMPLE_FMT_S16, ctx.acmod);
            if (!EncodeFrame(f.data(), out)) return false;
        }
        pending.erase(pending.begin(), pending.begin() + pos);
        return true;
    }

    bool Finish(std::vector<uint8_t>& out) override {
        // last partial frame padded with silence, one silent frame for the encoder's look-ahead,
        // then flush the frames still inside the encoder (it may run several threads).
        std::vector<int16_t> f(kFrame * ch, 0);
        if (!pending.empty()) {
            std::copy(pending.begin(), pending.end(), f.begin());
            g_aften.remap(f.data(), static_cast<int>(kFrame), static_cast<int>(ch), A52_SAMPLE_FMT_S16, ctx.acmod);
            if (!EncodeFrame(f.data(), out)) return false;
            pending.clear();
        }
        std::fill(f.begin(), f.end(), int16_t{0});
        if (!EncodeFrame(f.data(), out)) return false;
        for (int i = 0; i < 64; ++i) {
            const int n = g_aften.encodeFrame(&ctx, frameBuf.data(), nullptr);
            if (n <= 0) break;
            out.insert(out.end(), frameBuf.begin(), frameBuf.begin() + n);
        }
        return true;
    }

    const wchar_t* Name() const override { return L"Aften"; }
};
#endif

}  // namespace

// ---------------------------------------------------------------- Ac3Encoder

Ac3Encoder::Ac3Encoder() = default;
Ac3Encoder::~Ac3Encoder() = default;

uint32_t Ac3Encoder::DefaultKbps(uint32_t channels) {
    switch (channels) {
        case 1: return 96;
        case 2: return 192;
        case 3: return 320;
        case 4: return 384;
        default: return 448;
    }
}

bool Ac3Encoder::WindowsAvailable() {
    ComPtr<IMFTransform> t;
    return SUCCEEDED(CoCreateInstance(kDolbyEncoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&t)));
}

bool Ac3Encoder::AftenAvailable() {
#ifdef OPENREC_HAVE_AFTEN
    return g_aften.Load();
#else
    return false;
#endif
}

bool Ac3Encoder::Open(uint32_t channels, uint32_t rate, uint32_t kbps, Ac3Backend backend, std::wstring& error) {
    impl_.reset();
    if (channels < 1 || channels > 6) {
        error = trw(L"AC-3 admite de 1 a 6 canales (hasta 5.1).", L"AC-3 takes 1 to 6 channels (up to 5.1).");
        return false;
    }
    if (rate != 48000 && rate != 44100 && rate != 32000) {
        error = trw(L"AC-3 necesita 48, 44,1 o 32 kHz.", L"AC-3 needs 48, 44.1 or 32 kHz.");
        return false;
    }
    kbps_ = SnapKbps(kbps ? kbps : DefaultKbps(channels));
    std::wstring winErr, aftenErr;
    if (backend != Ac3Backend::Aften) {
        auto m = std::make_unique<MfImpl>();
        if (m->Open(channels, rate, kbps_, winErr)) {
            if (m->negotiatedKbps) kbps_ = m->negotiatedKbps;
            impl_ = std::move(m);
            return true;
        }
    }
#ifdef OPENREC_HAVE_AFTEN
    if (backend != Ac3Backend::Windows) {
        auto a = std::make_unique<AftenImpl>();
        if (a->Open(channels, rate, kbps_, aftenErr)) {
            impl_ = std::move(a);
            return true;
        }
    }
#endif
    error = !winErr.empty() && !aftenErr.empty() ? winErr + L" " + aftenErr : !winErr.empty() ? winErr : aftenErr;
    if (error.empty()) error = trw(L"No hay codificador AC-3 disponible.", L"No AC-3 encoder is available.");
    return false;
}

bool Ac3Encoder::Encode(const int16_t* pcm, size_t frames, std::vector<uint8_t>& out) {
    return impl_ && impl_->Encode(pcm, frames, out);
}

bool Ac3Encoder::Finish(std::vector<uint8_t>& out) { return impl_ && impl_->Finish(out); }

const wchar_t* Ac3Encoder::BackendName() const { return impl_ ? impl_->Name() : L""; }

size_t Ac3FrameBytes(const uint8_t* p, size_t avail) {
    if (avail < 5 || p[0] != 0x0B || p[1] != 0x77) return 0;
    static const uint16_t kbps[19] = {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640};
    static const uint16_t words441[19] = {69, 87, 104, 121, 139, 174, 208, 243, 278, 348, 417, 487, 557, 696, 835, 975, 1114, 1253, 1393};
    const unsigned fscod = p[4] >> 6, code = p[4] & 0x3F;
    if (code >= 38) return 0;
    switch (fscod) {
        case 0: return size_t{kbps[code / 2]} * 2 * 2;                 // 48 kHz: 2 words per kbit/s
        case 1: return size_t{words441[code / 2] + (code & 1)} * 2;   // 44.1 kHz: odd codes are padded
        case 2: return size_t{kbps[code / 2]} * 3 * 2;                 // 32 kHz
        default: return 0;
    }
}

void Downmix71To51(const int16_t* in, size_t frames, std::vector<int16_t>& out) {
    out.resize(frames * 6);
    constexpr float k = 0.70710678f;   // -3 dB
    for (size_t f = 0; f < frames; ++f) {
        const int16_t* s = in + f * 8;
        int16_t* d = out.data() + f * 6;
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
        d[3] = s[3];
        d[4] = static_cast<int16_t>(std::clamp((s[4] + s[6]) * k, -32768.0f, 32767.0f));
        d[5] = static_cast<int16_t>(std::clamp((s[5] + s[7]) * k, -32768.0f, 32767.0f));
    }
}
