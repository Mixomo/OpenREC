#include "hw_caps.h"

#include <windows.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mfidl.h>
#include <wrl/client.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace {

GpuVendor VendorFromId(uint32_t id) {
    switch (id) {
        case 0x10DE: return GpuVendor::Nvidia;
        case 0x1002:
        case 0x1022: return GpuVendor::Amd;
        case 0x8086: return GpuVendor::Intel;
        case 0x1414: return GpuVendor::Microsoft;
        default:     return GpuVendor::Other;
    }
}

GUID SubtypeFor(VideoCodec c) {
    switch (c) {
        case VideoCodec::HEVC: return MFVideoFormat_HEVC;
        case VideoCodec::AV1:  return MFVideoFormat_AV1;
        default:               return MFVideoFormat_H264;
    }
}

std::wstring FriendlyName(IMFActivate* a) {
    WCHAR name[256]{};
    UINT32 len = 0;
    if (SUCCEEDED(a->GetString(MFT_FRIENDLY_NAME_Attribute, name, _countof(name), &len))) return name;
    return L"(unnamed encoder)";
}

}  // namespace

// DXGI_ADAPTER_DESC::DedicatedVideoMemory is a SIZE_T, so a 32-bit process sees it clamped (a 24 GB card
// reports 3 GB). The kernel-mode thunk returns the segment sizes as 64-bit values in either build.
uint64_t DedicatedVramBytes(uint32_t luidLow, int32_t luidHigh, uint64_t fallback) {
    struct OpenFromLuid { LUID luid; UINT hAdapter; };
    struct QueryInfo { UINT hAdapter; UINT type; void* data; UINT size; };
    struct SegmentSizes { ULONGLONG dedicatedVideo, dedicatedSystem, sharedSystem; };
    struct CloseAdapter { UINT hAdapter; };
    using PFN_Open = LONG(APIENTRY*)(OpenFromLuid*);
    using PFN_Query = LONG(APIENTRY*)(QueryInfo*);
    using PFN_Close = LONG(APIENTRY*)(CloseAdapter*);
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi) gdi = LoadLibraryW(L"gdi32.dll");
    if (!gdi) return fallback;
    auto open = reinterpret_cast<PFN_Open>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid"));
    auto query = reinterpret_cast<PFN_Query>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
    auto close = reinterpret_cast<PFN_Close>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
    if (!open || !query || !close) return fallback;
    OpenFromLuid o{};
    o.luid.LowPart = luidLow;
    o.luid.HighPart = luidHigh;
    if (open(&o) != 0) return fallback;
    SegmentSizes seg{};
    QueryInfo q{o.hAdapter, 3 /* KMTQAITYPE_GETSEGMENTSIZE */, &seg, sizeof(seg)};
    const bool ok = query(&q) == 0 && seg.dedicatedVideo > 0;
    CloseAdapter c{o.hAdapter};
    close(&c);
    return ok ? std::max<uint64_t>(seg.dedicatedVideo, fallback) : fallback;
}

namespace {

void EnumerateGpus(std::vector<GpuInfo>& out) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;   // WARP / Basic Render Driver
        GpuInfo g;
        g.name = d.Description;
        g.vendorId = d.VendorId;
        g.vendor = VendorFromId(d.VendorId);
        g.dedicatedVram = DedicatedVramBytes(d.AdapterLuid.LowPart, d.AdapterLuid.HighPart, d.DedicatedVideoMemory);
        g.luid = (static_cast<uint64_t>(static_cast<uint32_t>(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart;
        out.push_back(std::move(g));
    }
}

bool AlreadyListed(const std::vector<EncoderInfo>& list, VideoCodec codec, const std::wstring& name, int gpu) {
    return std::any_of(list.begin(), list.end(), [&](const EncoderInfo& e) {
        return e.codec == codec && e.friendlyName == name && e.gpuIndex == gpu;
    });
}

// Hardware encoders that run on one specific adapter (MFTEnum2 + MFT_ENUM_ADAPTER_LUID).
void EnumerateHardware(const std::vector<GpuInfo>& gpus, VideoCodec codec, std::vector<EncoderInfo>& out) {
    MFT_REGISTER_TYPE_INFO outType{MFMediaType_Video, SubtypeFor(codec)};
    for (int gi = 0; gi < static_cast<int>(gpus.size()); ++gi) {
        ComPtr<IMFAttributes> filter;
        MFCreateAttributes(&filter, 1);
        filter->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const UINT8*>(&gpus[gi].luid), sizeof(LUID));
        IMFActivate** list = nullptr;
        UINT32 count = 0;
        HRESULT hr = MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                              nullptr, &outType, filter.Get(), &list, &count);
        if (FAILED(hr)) continue;
        for (UINT32 i = 0; i < count; ++i) {
            std::wstring name = FriendlyName(list[i]);
            if (!AlreadyListed(out, codec, name, gi)) {
                EncoderInfo e;
                e.friendlyName = name;
                e.codec = codec;
                e.hardware = true;
                e.gpuIndex = gi;
                e.vendor = gpus[gi].vendor;
                e.adapterLuid = gpus[gi].luid;
                list[i]->AddRef();
                e.activate = list[i];
                out.push_back(std::move(e));
            }
            list[i]->Release();
        }
        CoTaskMemFree(list);
    }
}

void EnumerateSoftware(VideoCodec codec, std::vector<EncoderInfo>& out) {
    MFT_REGISTER_TYPE_INFO outType{MFMediaType_Video, SubtypeFor(codec)};
    IMFActivate** list = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                           MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                           nullptr, &outType, &list, &count);
    if (FAILED(hr)) return;
    for (UINT32 i = 0; i < count; ++i) {
        std::wstring name = FriendlyName(list[i]);
        if (!AlreadyListed(out, codec, name, -1)) {
            EncoderInfo e;
            e.friendlyName = name;
            e.codec = codec;
            e.hardware = false;
            e.vendor = GpuVendor::Microsoft;
            list[i]->AddRef();
            e.activate = list[i];
            out.push_back(std::move(e));
        }
        list[i]->Release();
    }
    CoTaskMemFree(list);
}

} // namespace

std::wstring EncoderInfo::Key() const {
    return std::wstring(ShortName(codec)) + L"|" + friendlyName + L"|" + std::to_wstring(gpuIndex);
}

bool HwCaps::HasHardware(VideoCodec codec) const {
    return std::any_of(encoders.begin(), encoders.end(),
                       [&](const EncoderInfo& e) { return e.codec == codec && e.hardware && e.usable; });
}

const EncoderInfo* HwCaps::FindByKey(const std::wstring& key) const {
    for (const auto& e : encoders)
        if (e.Key() == key) return &e;
    return nullptr;
}

std::vector<const EncoderInfo*> HwCaps::ForCodec(VideoCodec codec, bool includeSoftware) const {
    std::vector<const EncoderInfo*> r;
    for (const auto& e : encoders)
        if (e.codec == codec && e.hardware) r.push_back(&e);
    if (includeSoftware)
        for (const auto& e : encoders)
            if (e.codec == codec && !e.hardware) r.push_back(&e);
    return r;
}

void HwCaps::Release() {
    for (auto& e : encoders) {
        if (e.activate) static_cast<IMFActivate*>(e.activate)->Release();
        e.activate = nullptr;
    }
    encoders.clear();
    gpus.clear();
}

bool DetectHardware(HwCaps& out) {
    out.Release();
    EnumerateGpus(out.gpus);
    for (VideoCodec c : {VideoCodec::H264, VideoCodec::HEVC, VideoCodec::AV1}) EnumerateHardware(out.gpus, c, out.encoders);
    for (VideoCodec c : {VideoCodec::H264, VideoCodec::HEVC, VideoCodec::AV1}) EnumerateSoftware(c, out.encoders);
    return !out.gpus.empty();
}

const wchar_t* ToString(GpuVendor v) {
    switch (v) {
        case GpuVendor::Nvidia:    return L"NVIDIA NVENC";
        case GpuVendor::Amd:       return L"AMD AMF";
        case GpuVendor::Intel:     return L"Intel Quick Sync";
        case GpuVendor::Microsoft: return L"Microsoft (software)";
        default:                   return L"Other";
    }
}

const wchar_t* ToString(VideoCodec c) {
    switch (c) {
        case VideoCodec::HEVC: return L"H.265 / HEVC";
        case VideoCodec::AV1:  return L"AV1";
        default:               return L"H.264 / AVC";
    }
}

const wchar_t* ShortName(VideoCodec c) {
    switch (c) {
        case VideoCodec::HEVC: return L"HEVC";
        case VideoCodec::AV1:  return L"AV1";
        default:               return L"H.264";
    }
}

// A new IMFActivate for the same encoder: an IMFActivate hands out one encoder instance at a time, so a
// second encoder running at once (frame rate comparison in separate files) needs its own.
IMFActivate* FreshActivate(const EncoderInfo& e) {
    MFT_REGISTER_TYPE_INFO outType{MFMediaType_Video, SubtypeFor(e.codec)};
    IMFActivate** list = nullptr;
    UINT32 count = 0;
    HRESULT hr;
    if (e.hardware) {
        ComPtr<IMFAttributes> filter;
        MFCreateAttributes(&filter, 1);
        const LUID luid{static_cast<DWORD>(e.adapterLuid & 0xFFFFFFFF), static_cast<LONG>(e.adapterLuid >> 32)};
        filter->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const UINT8*>(&luid), sizeof(LUID));
        hr = MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, nullptr, &outType, filter.Get(),
                      &list, &count);
    } else {
        hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                       MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER, nullptr,
                       &outType, &list, &count);
    }
    if (FAILED(hr)) return nullptr;
    IMFActivate* found = nullptr;
    for (UINT32 i = 0; i < count; ++i) {
        if (!found && FriendlyName(list[i]) == e.friendlyName) found = list[i];
        else list[i]->Release();
    }
    CoTaskMemFree(list);
    return found;
}
