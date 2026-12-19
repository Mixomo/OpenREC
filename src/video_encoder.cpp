#include "i18n.h"
#include "video_encoder.h"
#include "media_types.h"

#include <windows.h>
#include <d3d10_1.h>    // ID3D10Multithread
#include <dxgi1_4.h>
#include <strmif.h>     // ICodecAPI
#include <codecapi.h>
#include <mferror.h>

#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

GUID OutputSubtype(VideoCodec c) {
    switch (c) {
        case VideoCodec::HEVC: return MFVideoFormat_HEVC;
        case VideoCodec::AV1:  return MFVideoFormat_AV1;
        default:               return MFVideoFormat_H264;
    }
}

std::wstring Hex(HRESULT hr) {
    wchar_t b[16];
    swprintf(b, 16, L"0x%08X", static_cast<unsigned>(hr));
    return b;
}

void SetColour(IMFMediaType* t, const EncoderConfig& c) {
    t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    if (c.hdr10) {
        t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT2020);
        t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_2084);
        t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT2020_10);
    } else {
        t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
        t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    }
}

} // namespace

GUID EncoderInputSubtype(const EncoderConfig& cfg) {
    return cfg.tenBit ? MFVideoFormat_P010 : MFVideoFormat_NV12;
}

bool VideoEncoder::Open(IMFActivate* activate, ID3D11Device* device, const EncoderConfig& cfg, std::wstring& error) {
    Close();
    cfg_ = cfg;
    if (cfg_.codec == VideoCodec::H264 && cfg_.tenBit) {
        error = trw(L"Windows no admite H.264 de 10 bits; usa HEVC o AV1", L"H.264 10-bit is not supported by Windows encoders; use HEVC or AV1");
        return false;
    }
    activate_ = activate;
    activate_->AddRef();

    HRESULT hr = activate_->ActivateObject(IID_PPV_ARGS(&mft_));
    if (FAILED(hr)) { error = trw(L"No se pudo iniciar el codificador ", L"Could not start the encoder ") + Hex(hr); return false; }

    ComPtr<IMFAttributes> attrs;
    mft_->GetAttributes(&attrs);   // software MFTs may not expose attributes
    if (attrs) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            if (FAILED(mft_.As(&events_))) { error = trw(L"Codificador asíncrono sin generador de eventos", L"Async encoder without event generator"); return false; }
            async_ = true;
        }
        UINT32 aware = 0;
        if (device && SUCCEEDED(attrs->GetUINT32(MF_SA_D3D11_AWARE, &aware)) && aware) {
            UINT token = 0;
            if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &manager_)) &&
                SUCCEEDED(manager_->ResetDevice(device, token)) &&
                SUCCEEDED(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager_.Get())))) {
                d3d_ = true;
            } else {
                manager_.Reset();
            }
        }
    }

    DWORD inCount = 0, outCount = 0;
    mft_->GetStreamCount(&inCount, &outCount);
    if (FAILED(mft_->GetStreamIDs(1, &inId_, 1, &outId_))) { inId_ = 0; outId_ = 0; }   // E_NOTIMPL: ids are 0

    ConfigureCodecApi();   // rate control must be known before the output type is set
    hr = SetTypes(error);
    if (FAILED(hr)) return false;
    ConfigureCodecApi();   // some encoders only accept bitrates once the types are set

    MFT_OUTPUT_STREAM_INFO info{};
    mft_->GetOutputStreamInfo(outId_, &info);
    providesSamples_ = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    outBufferSize_ = info.cbSize ? info.cbSize : cfg_.width * cfg_.height * 2;

    mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    hr = mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    if (FAILED(hr)) { error = trw(L"El codificador no quiso empezar el flujo ", L"Encoder refused to start streaming ") + Hex(hr); return false; }
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    streaming_ = true;
    return true;
}

HRESULT VideoEncoder::ConfigureCodecApi() {
    ComPtr<ICodecAPI> api;
    if (FAILED(mft_.As(&api))) return S_FALSE;
    auto set = [&](const GUID& key, ULONG value) {
        if (api->IsSupported(&key) != S_OK) return;
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_UI4;
        v.ulVal = value;
        api->SetValue(&key, &v);
    };
    switch (cfg_.rateControl) {
        case RateControl::CBR:
            set(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
            set(CODECAPI_AVEncCommonMeanBitRate, cfg_.bitrateKbps * 1000);
            break;
        case RateControl::VBR:
            set(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_PeakConstrainedVBR);
            set(CODECAPI_AVEncCommonMeanBitRate, cfg_.bitrateKbps * 1000);
            set(CODECAPI_AVEncCommonMaxBitRate, cfg_.bitrateKbps * 1500);
            break;
        case RateControl::Quality:
            set(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_Quality);
            set(CODECAPI_AVEncCommonQuality, cfg_.quality);
            break;
    }
    set(CODECAPI_AVEncMPVGOPSize, static_cast<UINT32>(std::lround(cfg_.fps * 2)));           // keyframe every 2 s (seekable, edit friendly)
    set(CODECAPI_AVEncMPVDefaultBPictureCount, 0);        // no B-frames: lower latency, simpler muxing
    // Colour signalling written into the bitstream (VUI / sequence header). Media-type colour
    // attributes are enough for NVENC, other encoders only honour these. The eAVEncVideoColor*
    // values equal the MFVideo* enums.
    for (const GUID* key : {&CODECAPI_AVEncVideoInputColorPrimaries, &CODECAPI_AVEncVideoOutputColorPrimaries})
        set(*key, cfg_.hdr10 ? MFVideoPrimaries_BT2020 : MFVideoPrimaries_BT709);
    for (const GUID* key : {&CODECAPI_AVEncVideoInputColorTransferFunction, &CODECAPI_AVEncVideoOutputColorTransferFunction})
        set(*key, cfg_.hdr10 ? MFVideoTransFunc_2084 : MFVideoTransFunc_709);
    for (const GUID* key : {&CODECAPI_AVEncVideoInputColorTransferMatrix, &CODECAPI_AVEncVideoOutputColorTransferMatrix})
        set(*key, cfg_.hdr10 ? MFVideoTransferMatrix_BT2020_10 : MFVideoTransferMatrix_BT709);
    for (const GUID* key : {&CODECAPI_AVEncVideoInputColorNominalRange, &CODECAPI_AVEncVideoOutputColorNominalRange})
        set(*key, MFNominalRange_16_235);
    return S_OK;
}

HRESULT VideoEncoder::SetTypes(std::wstring& error) {
    // Output first: encoders derive the acceptable input types from it.
    ComPtr<IMFMediaType> out;
    MFCreateMediaType(&out);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, OutputSubtype(cfg_.codec));
    out->SetUINT32(MF_MT_AVG_BITRATE, cfg_.bitrateKbps * 1000);
    MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, cfg_.width, cfg_.height);
    SetFrameRate(out.Get(), cfg_.fps);
    MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    switch (cfg_.codec) {
        case VideoCodec::H264: out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High); break;
        case VideoCodec::HEVC: out->SetUINT32(MF_MT_MPEG2_PROFILE, cfg_.tenBit ? eAVEncH265VProfile_Main_420_10 : eAVEncH265VProfile_Main_420_8); break;
        case VideoCodec::AV1:  out->SetUINT32(MF_MT_MPEG2_PROFILE, cfg_.tenBit ? eAVEncAV1VProfile_Main_420_10 : eAVEncAV1VProfile_Main_420_8); break;
    }
    SetColour(out.Get(), cfg_);
    HRESULT hr = mft_->SetOutputType(outId_, out.Get(), 0);
    if (FAILED(hr)) {
        // Retry without the optional attributes some drivers reject.
        out->DeleteItem(MF_MT_MPEG2_PROFILE);
        out->DeleteItem(MF_MT_VIDEO_NOMINAL_RANGE);
        hr = mft_->SetOutputType(outId_, out.Get(), 0);
    }
    if (FAILED(hr)) {
        error = std::wstring(trw(L"El codificador rechazó el ", L"Encoder rejected the ")) + ShortName(cfg_.codec) + (cfg_.tenBit ? L" 10-bit" : L"") +
                L" output type " + Hex(hr);
        return hr;
    }

    const GUID inSub = EncoderInputSubtype(cfg_);
    ComPtr<IMFMediaType> in;
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, inSub);
    MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, cfg_.width, cfg_.height);
    SetFrameRate(in.Get(), cfg_.fps);
    MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    SetColour(in.Get(), cfg_);
    hr = mft_->SetInputType(inId_, in.Get(), 0);
    if (FAILED(hr)) {
        // Use the encoder's own description of the format, with our size and rate.
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> avail;
            if (FAILED(mft_->GetInputAvailableType(inId_, i, &avail))) break;
            GUID sub{};
            avail->GetGUID(MF_MT_SUBTYPE, &sub);
            if (sub != inSub) continue;
            MFSetAttributeSize(avail.Get(), MF_MT_FRAME_SIZE, cfg_.width, cfg_.height);
            SetFrameRate(avail.Get(), cfg_.fps);
            SetColour(avail.Get(), cfg_);
            hr = mft_->SetInputType(inId_, avail.Get(), 0);
            if (FAILED(hr)) {
                avail->DeleteItem(MF_MT_VIDEO_NOMINAL_RANGE);
                hr = mft_->SetInputType(inId_, avail.Get(), 0);
            }
            if (SUCCEEDED(hr)) break;
        }
    }
    if (FAILED(hr)) {
        error = std::wstring(trw(L"El codificador rechazó el ", L"Encoder rejected the ")) + (cfg_.tenBit ? L"P010" : L"NV12") + L" input " + Hex(hr);
        return hr;
    }
    return S_OK;
}

HRESULT VideoEncoder::PullOutput() {
    MFT_OUTPUT_DATA_BUFFER ob{};
    ob.dwStreamID = outId_;
    ComPtr<IMFSample> own;
    if (!providesSamples_) {
        ComPtr<IMFMediaBuffer> buf;
        MFCreateSample(&own);
        MFCreateMemoryBuffer(outBufferSize_, &buf);
        own->AddBuffer(buf.Get());
        ob.pSample = own.Get();
    }
    DWORD status = 0;
    HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
    if (ob.pEvents) ob.pEvents->Release();
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        // New output format (e.g. the encoder finalised its parameter sets): accept it.
        ComPtr<IMFMediaType> t;
        if (SUCCEEDED(mft_->GetOutputAvailableType(outId_, 0, &t))) mft_->SetOutputType(outId_, t.Get(), 0);
        MFT_OUTPUT_STREAM_INFO info{};
        mft_->GetOutputStreamInfo(outId_, &info);
        if (info.cbSize) outBufferSize_ = info.cbSize;
        if (providesSamples_ && ob.pSample) ob.pSample->Release();
        return S_OK;
    }
    if (FAILED(hr)) {
        if (providesSamples_ && ob.pSample) ob.pSample->Release();
        return hr;
    }
    HRESULT cb = S_OK;
    if (ob.pSample && onOutput) cb = onOutput(ob.pSample);
    if (providesSamples_ && ob.pSample) ob.pSample->Release();
    return cb;
}

HRESULT VideoEncoder::PullAllSync() {
    for (;;) {
        HRESULT hr = PullOutput();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
        if (FAILED(hr)) return hr;
    }
}

HRESULT VideoEncoder::PumpEvent(bool wait, DWORD timeoutMs) {
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        ComPtr<IMFMediaEvent> ev;
        HRESULT hr = events_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) {
            if (!wait) return S_FALSE;
            if (GetTickCount64() - start > timeoutMs) return MF_E_TRANSFORM_ASYNC_LOCKED;   // encoder stalled
            Sleep(0);
            continue;
        }
        if (FAILED(hr)) return hr;
        MediaEventType type = MEUnknown;
        ev->GetType(&type);
        HRESULT status = S_OK;
        ev->GetStatus(&status);
        if (FAILED(status)) return status;
        switch (type) {
            case METransformNeedInput: ++needInput_; break;
            case METransformHaveOutput: {
                HRESULT h = PullOutput();
                if (FAILED(h) && h != MF_E_TRANSFORM_NEED_MORE_INPUT) return h;
                break;
            }
            case METransformDrainComplete: drained_ = true; break;
            default: break;
        }
        return S_OK;
    }
}

HRESULT VideoEncoder::Encode(IMFSample* frame) {
    if (!mft_) return E_UNEXPECTED;
    if (async_) {
        // A busy GPU (a demanding game on the same card, two encoders at once) can keep an async encoder from
        // asking for input for a moment: drop this frame rather than end the recording, unless it lasts.
        while (needInput_ == 0) {
            HRESULT hr = PumpEvent(true, 250);
            if (hr == MF_E_TRANSFORM_ASYNC_LOCKED) {
                const ULONGLONG now = GetTickCount64();
                if (!busySince_) busySince_ = now;
                return now - busySince_ > 10'000 ? MF_E_TRANSFORM_ASYNC_LOCKED : MF_E_NOTACCEPTING;
            }
            if (FAILED(hr)) return hr;
        }
        busySince_ = 0;
        HRESULT hr = mft_->ProcessInput(inId_, frame, 0);
        if (FAILED(hr)) return hr;
        --needInput_;
        while (PumpEvent(false, 0) == S_OK) {}
        return S_OK;
    }
    HRESULT hr = mft_->ProcessInput(inId_, frame, 0);
    if (hr == MF_E_NOTACCEPTING) {
        hr = PullAllSync();
        if (FAILED(hr)) return hr;
        hr = mft_->ProcessInput(inId_, frame, 0);
    }
    if (FAILED(hr)) return hr;
    return PullAllSync();
}

HRESULT VideoEncoder::Drain() {
    if (!mft_ || !streaming_) return S_OK;
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    HRESULT hr = mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    if (FAILED(hr)) return hr;
    if (async_) {
        drained_ = false;
        while (!drained_) {
            hr = PumpEvent(true, 3000);
            if (FAILED(hr)) return hr;
        }
        return S_OK;
    }
    return PullAllSync();
}

HRESULT VideoEncoder::CurrentOutputType(IMFMediaType** type) {
    if (!mft_) return E_UNEXPECTED;
    return mft_->GetOutputCurrentType(outId_, type);
}

void ApplyEncoderProbe(HwCaps& caps, const std::vector<EncoderProbeResult>& results) {
    if (results.size() != caps.encoders.size()) return;   // hardware was rescanned meanwhile
    for (size_t i = 0; i < results.size(); ++i) {
        caps.encoders[i].usable = results[i].usable;
        caps.encoders[i].tenBit = results[i].tenBit;
        caps.encoders[i].probeError = results[i].error;
        caps.encoders[i].probed = true;
    }
}

std::vector<EncoderProbeResult> RunEncoderProbe(const HwCaps& caps) {
    std::vector<EncoderProbeResult> results(caps.encoders.size());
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
            D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                              levels, _countof(levels), D3D11_SDK_VERSION, &devices[gpu], nullptr, nullptr);
            ComPtr<ID3D10Multithread> mt;
            if (devices[gpu] && SUCCEEDED(devices[gpu].As(&mt))) mt->SetMultithreadProtected(TRUE);
        }
        return devices[gpu].Get();
    };
    for (size_t i = 0; i < caps.encoders.size(); ++i) {
        const EncoderInfo& e = caps.encoders[i];
        EncoderProbeResult& r = results[i];
        EncoderConfig cfg;
        cfg.codec = e.codec;
        cfg.width = 1280;
        cfg.height = 720;
        cfg.fps = 30;
        cfg.bitrateKbps = 4000;
        ID3D11Device* dev = e.hardware ? deviceFor(e.gpuIndex) : nullptr;
        VideoEncoder probe;
        std::wstring err;
        r.usable = probe.Open(static_cast<IMFActivate*>(e.activate), dev, cfg, err);
        if (!r.usable) r.error = err;
        probe.Close();
        if (r.usable && e.codec != VideoCodec::H264) {
            cfg.tenBit = true;
            VideoEncoder probe10;
            r.tenBit = probe10.Open(static_cast<IMFActivate*>(e.activate), dev, cfg, err);
            probe10.Close();
        }
    }
    return results;
}

void VideoEncoder::Close() {
    if (mft_) {
        if (streaming_) {
            mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);   // drop what is still queued inside
            mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        }
        if (d3d_) mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
        // Async encoders (NVENC, Quick Sync, AMF) run work items on their own Media Foundation queue. Releasing
        // them without IMFShutdown::Shutdown leaves items queued that then run on freed memory (a crash in
        // nvEncMFT*.dll seconds later, on a work-queue thread). Shutdown stops the queue and waits for it.
        ComPtr<IMFShutdown> shutdown;
        if (async_ && SUCCEEDED(mft_.As(&shutdown))) shutdown->Shutdown();
    }
    streaming_ = false;
    events_.Reset();
    mft_.Reset();
    manager_.Reset();
    if (activate_) {
        activate_->ShutdownObject();   // lets the same IMFActivate create a fresh encoder next time
        activate_->Release();
        activate_ = nullptr;
    }
    async_ = d3d_ = providesSamples_ = drained_ = false;
    needInput_ = 0;
    busySince_ = 0;
}
