// Drives one Media Foundation encoder MFT directly (the one the user picked), instead of letting
// the sink writer choose. Handles synchronous software MFTs and asynchronous hardware MFTs, with
// D3D11 surface input (zero-copy) when the MFT is D3D11-aware.
#pragma once

#include "config.h"

#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <functional>
#include <string>
#include <vector>

struct EncoderConfig {
    VideoCodec codec = VideoCodec::HEVC;
    UINT width = 1920, height = 1080;
    double fps = 60;          // decimals allowed: 29.97, 59.94
    bool tenBit = false;      // P010 input, Main10 / AV1 10-bit
    bool hdr10 = false;       // BT.2020 + PQ colour signalling (requires tenBit)
    RateControl rateControl = RateControl::VBR;
    UINT bitrateKbps = 40000;
    UINT quality = 75;
};

class VideoEncoder {
public:
    ~VideoEncoder() { Close(); }

    // activate: the encoder's IMFActivate. device: D3D11 device the encoder should use
    // (nullptr = system-memory input). Returns false with a readable error.
    bool Open(IMFActivate* activate, ID3D11Device* device, const EncoderConfig& cfg, std::wstring& error);
    void Close();

    bool UsesD3D() const { return d3d_; }
    bool IsAsync() const { return async_; }
    const EncoderConfig& Config() const { return cfg_; }

    // Submits one uncompressed frame; compressed samples are delivered through onOutput.
    // MF_E_NOTACCEPTING: the encoder is busy (no room for a frame within a quarter of a second); this frame is
    // dropped and the recording goes on. MF_E_TRANSFORM_ASYNC_LOCKED: it has not taken a frame for 10 s.
    HRESULT Encode(IMFSample* frame);
    // Flushes all pending frames (end of recording).
    HRESULT Drain();
    // Current output media type (codec private data included once the encoder produced it).
    HRESULT CurrentOutputType(IMFMediaType** type);

    std::function<HRESULT(IMFSample*)> onOutput;

private:
    HRESULT ConfigureCodecApi();
    HRESULT SetTypes(std::wstring& error);
    HRESULT PumpEvent(bool wait, DWORD timeoutMs);   // S_OK = handled one, S_FALSE = none pending
    HRESULT PullOutput();                            // one ProcessOutput call
    HRESULT PullAllSync();

    Microsoft::WRL::ComPtr<IMFTransform> mft_;
    Microsoft::WRL::ComPtr<IMFMediaEventGenerator> events_;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> manager_;
    IMFActivate* activate_ = nullptr;
    EncoderConfig cfg_;
    DWORD inId_ = 0, outId_ = 0;
    bool async_ = false, d3d_ = false, providesSamples_ = false, drained_ = false, streaming_ = false;
    DWORD outBufferSize_ = 0;
    int needInput_ = 0;
    ULONGLONG busySince_ = 0;   // first frame the encoder had no room for (0: taking frames)
};

// Guid of the uncompressed input format for the configuration (NV12 or P010).
GUID EncoderInputSubtype(const EncoderConfig& cfg);

// Test-opens every encoder (720p, 8-bit and 10-bit) on its own GPU and records whether it really
// works. Takes a couple of seconds in total, so the GUI runs RunEncoderProbe on a worker thread
// (it only reads `caps`) and applies the result on the UI thread.
struct EncoderProbeResult {
    bool usable = false, tenBit = false;
    std::wstring error;
};
std::vector<EncoderProbeResult> RunEncoderProbe(const HwCaps& caps);
void ApplyEncoderProbe(HwCaps& caps, const std::vector<EncoderProbeResult>& results);
inline void ProbeEncoders(HwCaps& caps) { ApplyEncoderProbe(caps, RunEncoderProbe(caps)); }
