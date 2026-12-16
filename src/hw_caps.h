// Hardware capability detection: GPUs (DXGI) and the video encoders their drivers declare
// (Media Foundation MFTs: NVIDIA NVENC, AMD AMF, Intel Quick Sync), enumerated per adapter so
// each encoder is tied to the GPU that runs it. Software encoders are listed too.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

enum class GpuVendor { Nvidia, Amd, Intel, Microsoft, Other };
enum class VideoCodec { H264, HEVC, AV1 };

struct GpuInfo {
    std::wstring name;
    GpuVendor vendor = GpuVendor::Other;
    uint32_t vendorId = 0;
    uint64_t dedicatedVram = 0;
    uint64_t luid = 0;            // adapter LUID packed as (HighPart << 32) | LowPart
};

struct EncoderInfo {
    std::wstring friendlyName;    // e.g. "NVIDIA HEVC Encoder MFT"
    VideoCodec codec = VideoCodec::H264;
    GpuVendor vendor = GpuVendor::Other;
    bool hardware = false;
    int gpuIndex = -1;            // index into HwCaps::gpus, -1 for software encoders
    uint64_t adapterLuid = 0;     // 0 for software encoders
    void* activate = nullptr;     // IMFActivate* (owned, released by HwCaps::Release)
    // Filled by ProbeEncoders(): drivers sometimes register encoders the silicon lacks
    // (e.g. the AV1 MFT on Intel UHD 7xx), so each one is test-opened.
    bool probed = false;
    bool usable = true;
    bool tenBit = false;
    std::wstring probeError;

    // Stable key stored in settings: "<codec>|<friendly name>|<gpu index>"
    std::wstring Key() const;
};

// Dedicated VRAM of the adapter with this LUID, correct in 32-bit builds too; `fallback` when unknown.
uint64_t DedicatedVramBytes(uint32_t luidLow, int32_t luidHigh, uint64_t fallback);

struct HwCaps {
    std::vector<GpuInfo> gpus;
    std::vector<EncoderInfo> encoders;   // hardware first (per GPU), then software

    bool HasHardware(VideoCodec codec) const;
    const EncoderInfo* FindByKey(const std::wstring& key) const;
    // Encoders able to produce `codec`, in preference order.
    std::vector<const EncoderInfo*> ForCodec(VideoCodec codec, bool includeSoftware) const;
    void Release();

    HwCaps() = default;
    HwCaps(const HwCaps&) = delete;
    HwCaps& operator=(const HwCaps&) = delete;
    ~HwCaps() { Release(); }
};

// Enumerates GPUs and encoders. COM and Media Foundation must already be started.
bool DetectHardware(HwCaps& out);

const wchar_t* ToString(GpuVendor v);
const wchar_t* ToString(VideoCodec c);
const wchar_t* ShortName(VideoCodec c);   // "H.264", "HEVC", "AV1"

// A new activation object for encoder `e` (several of the same encoder at once); caller releases it.
struct IMFActivate;
IMFActivate* FreshActivate(const EncoderInfo& e);
