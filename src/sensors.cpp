#include "sensors.h"

#include "pawnio.h"

#include <windows.h>
#include <comdef.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wbemidl.h>
#include <winternl.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <map>
#include <regex>

using Microsoft::WRL::ComPtr;

namespace {

// ---- HWiNFO shared memory (documented layout, packed) ------------------------------------------
#pragma pack(push, 1)
struct HwiReading {
    DWORD type, sensorIndex, readingId;
    char labelOrig[128], labelUser[128], unit[16];
    double value, valueMin, valueMax, valueAvg;
};
struct HwiSensor {
    DWORD sensorId, sensorInst;
    char nameOrig[128], nameUser[128];
};
struct HwiHeader {
    DWORD signature, version, revision;
    __time64_t pollTime;
    DWORD sensorOffset, sensorSize, sensorCount;
    DWORD readingOffset, readingSize, readingCount;
};
#pragma pack(pop)
constexpr DWORD kHwiTemp = 1, kHwiPower = 5, kHwiClock = 6, kHwiUsage = 7;

// NVML subset (loaded from the NVIDIA driver's nvml.dll).
using nvmlDevice_t = void*;
struct nvmlUtilization_t { unsigned gpu, memory; };
struct nvmlMemory_t { unsigned long long total, free, used; };
using PFN_Init = int (*)();
using PFN_Count = int (*)(unsigned*);
using PFN_Handle = int (*)(unsigned, nvmlDevice_t*);
using PFN_Name = int (*)(nvmlDevice_t, char*, unsigned);
using PFN_Temp = int (*)(nvmlDevice_t, int, unsigned*);
using PFN_Power = int (*)(nvmlDevice_t, unsigned*);
using PFN_Util = int (*)(nvmlDevice_t, nvmlUtilization_t*);
using PFN_Clock = int (*)(nvmlDevice_t, int, unsigned*);
using PFN_Mem = int (*)(nvmlDevice_t, nvmlMemory_t*);

std::wstring Trim(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && iswspace(s[i])) ++i;
    return s.substr(i);
}

std::wstring Widen(const char* s) {
    std::wstring w;
    const int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    if (n > 1) {
        w.resize(n - 1);
        MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), n);
    }
    return w;
}

std::wstring LuidTag(uint64_t luid) {
    wchar_t b[64];
    swprintf(b, 64, L"luid_0x%08X_0x%08X", static_cast<unsigned>(luid >> 32), static_cast<unsigned>(luid & 0xFFFFFFFF));
    return b;
}

// Physical core -> logical processors (group 0), with the hybrid efficiency class.
struct PhysCore {
    std::vector<int> lps;
    int efficiency = 0;
};

std::vector<PhysCore> PhysicalCores() {
    std::vector<PhysCore> out;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    std::vector<uint8_t> buf(len);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()), &len))
        return out;
    for (DWORD off = 0; off < len;) {
        auto* e = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + off);
        PhysCore c;
        c.efficiency = e->Processor.EfficiencyClass;
        const KAFFINITY mask = e->Processor.GroupMask[0].Mask;
        const int groupBase = e->Processor.GroupMask[0].Group * 64;
        for (int b = 0; b < 64; ++b)
            if (mask & (KAFFINITY(1) << b)) c.lps.push_back(groupBase + b);
        out.push_back(c);
        off += e->Size;
    }
    return out;
}

} // namespace

struct SensorReader::Impl {
    // static info
    std::wstring cpuName;
    float baseMhz = 0;
    std::vector<PhysCore> phys;
    bool hybrid = false;
    // CPU usage per logical processor
    using NtQSI = NTSTATUS(NTAPI*)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG);
    NtQSI ntqsi = nullptr;
    std::vector<SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION> prev;
    // PDH
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER perf = nullptr, gpuUtil = nullptr, vramUsage = nullptr;
    // GPU
    uint64_t gpuLuid = 0;
    std::wstring gpuName;
    uint32_t gpuVendor = 0;
    uint64_t vramTotal = 0;
    HMODULE nvml = nullptr;
    nvmlDevice_t nvDev = nullptr;
    PFN_Temp nvTemp = nullptr;
    PFN_Power nvPower = nullptr;
    PFN_Util nvUtil = nullptr;
    PFN_Clock nvClock = nullptr;
    PFN_Mem nvMem = nullptr;
    PFN_Power nvFan = nullptr;   // same signature: (device, unsigned*)
    // LibreHardwareMonitor (WMI)
    ComPtr<IWbemServices> lhm;
    std::chrono::steady_clock::time_point lhmRetry{};

    Impl() {
        HKEY k;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &k) == ERROR_SUCCESS) {
            wchar_t name[256];
            DWORD n = sizeof(name);
            if (RegQueryValueExW(k, L"ProcessorNameString", nullptr, nullptr, reinterpret_cast<BYTE*>(name), &n) == ERROR_SUCCESS)
                cpuName = Trim(name);
            DWORD mhz = 0;
            n = sizeof(mhz);
            if (RegQueryValueExW(k, L"~MHz", nullptr, nullptr, reinterpret_cast<BYTE*>(&mhz), &n) == ERROR_SUCCESS) baseMhz = static_cast<float>(mhz);
            RegCloseKey(k);
        }
        phys = PhysicalCores();
        int minEff = 255, maxEff = 0;
        for (auto& c : phys) { minEff = std::min(minEff, c.efficiency); maxEff = std::max(maxEff, c.efficiency); }
        hybrid = maxEff > minEff;
        ntqsi = reinterpret_cast<NtQSI>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
        if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS) {
            PdhAddEnglishCounterW(query, L"\\Processor Information(_Total)\\% Processor Performance", 0, &perf);
            PdhAddEnglishCounterW(query, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &gpuUtil);
            PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &vramUsage);
            PdhCollectQueryData(query);
        }
    }

    ~Impl() {
        if (query) PdhCloseQuery(query);
        if (nvml) {
            if (auto shutdown = reinterpret_cast<int (*)()>(GetProcAddress(nvml, "nvmlShutdown"))) shutdown();
            FreeLibrary(nvml);
        }
    }

    void InitNvml() {
        if (nvml || gpuVendor != 0x10DE) return;
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        nvml = LoadLibraryW((std::wstring(sys) + L"\\nvml.dll").c_str());
        if (!nvml) return;
        auto init = reinterpret_cast<PFN_Init>(GetProcAddress(nvml, "nvmlInit_v2"));
        auto count = reinterpret_cast<PFN_Count>(GetProcAddress(nvml, "nvmlDeviceGetCount_v2"));
        auto handle = reinterpret_cast<PFN_Handle>(GetProcAddress(nvml, "nvmlDeviceGetHandleByIndex_v2"));
        auto name = reinterpret_cast<PFN_Name>(GetProcAddress(nvml, "nvmlDeviceGetName"));
        nvTemp = reinterpret_cast<PFN_Temp>(GetProcAddress(nvml, "nvmlDeviceGetTemperature"));
        nvPower = reinterpret_cast<PFN_Power>(GetProcAddress(nvml, "nvmlDeviceGetPowerUsage"));
        nvUtil = reinterpret_cast<PFN_Util>(GetProcAddress(nvml, "nvmlDeviceGetUtilizationRates"));
        nvClock = reinterpret_cast<PFN_Clock>(GetProcAddress(nvml, "nvmlDeviceGetClockInfo"));
        nvMem = reinterpret_cast<PFN_Mem>(GetProcAddress(nvml, "nvmlDeviceGetMemoryInfo"));
        nvFan = reinterpret_cast<PFN_Power>(GetProcAddress(nvml, "nvmlDeviceGetFanSpeed"));
        if (!init || !count || !handle || init() != 0) { FreeLibrary(nvml); nvml = nullptr; return; }
        unsigned n = 0;
        count(&n);
        for (unsigned i = 0; i < n; ++i) {   // pick the device whose name matches the DXGI adapter
            nvmlDevice_t d = nullptr;
            if (handle(i, &d) != 0) continue;
            char nm[96] = {};
            if (name) name(d, nm, sizeof(nm));
            if (!nvDev || gpuName.find(Widen(nm)) != std::wstring::npos) nvDev = d;
        }
    }

    void CpuUsage(SensorSnapshot& s) {
        if (!ntqsi) return;
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        std::vector<SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION> cur(si.dwNumberOfProcessors);
        if (ntqsi(SystemProcessorPerformanceInformation, cur.data(), static_cast<ULONG>(cur.size() * sizeof(cur[0])), nullptr) != 0) return;
        std::vector<float> lp(cur.size(), -1);
        if (prev.size() == cur.size()) {
            double sumBusy = 0, sumTotal = 0;
            for (size_t i = 0; i < cur.size(); ++i) {
                const double idle = static_cast<double>(cur[i].IdleTime.QuadPart - prev[i].IdleTime.QuadPart);
                const double total = static_cast<double>((cur[i].KernelTime.QuadPart - prev[i].KernelTime.QuadPart) +
                                                         (cur[i].UserTime.QuadPart - prev[i].UserTime.QuadPart));
                if (total > 0) lp[i] = static_cast<float>(std::clamp(100.0 * (1.0 - idle / total), 0.0, 100.0));
                sumBusy += total - idle;
                sumTotal += total;
            }
            if (sumTotal > 0) s.cpuUsage = static_cast<float>(100.0 * sumBusy / sumTotal);
            for (float v : lp) s.cpuMaxCoreUsage = std::max(s.cpuMaxCoreUsage, v);
        }
        prev = cur;
        int maxEff = 0;
        for (auto& c : phys) maxEff = std::max(maxEff, c.efficiency);
        for (size_t i = 0; i < phys.size(); ++i) {
            CoreSensor c;
            const bool pCore = phys[i].efficiency == maxEff;
            c.label = hybrid ? (pCore ? L"P" : L"E") + std::to_wstring(i) : std::to_wstring(i);
            float sum = 0;
            int n = 0;
            for (int l : phys[i].lps)
                if (l < static_cast<int>(lp.size()) && lp[l] >= 0) { sum += lp[l]; ++n; }
            if (n) c.usage = sum / n;
            s.cores.push_back(c);
        }
    }

    void Pdh(SensorSnapshot& s) {
        if (!query || PdhCollectQueryData(query) != ERROR_SUCCESS) return;
        PDH_FMT_COUNTERVALUE v;
        if (perf && PdhGetFormattedCounterValue(perf, PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS && baseMhz > 0)
            s.cpuMhz = static_cast<float>(v.doubleValue / 100.0 * baseMhz);
        const std::wstring tag = LuidTag(gpuLuid);
        auto sumArray = [&](PDH_HCOUNTER c, double& total) -> bool {
            DWORD size = 0, count = 0;
            if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &count, nullptr) != PDH_MORE_DATA) return false;
            std::vector<uint8_t> buf(size);
            auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
            if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &count, items) != ERROR_SUCCESS) return false;
            total = 0;
            for (DWORD i = 0; i < count; ++i)
                if (gpuLuid == 0 || wcsstr(items[i].szName, tag.c_str())) total += items[i].FmtValue.doubleValue;
            return true;
        };
        double t = 0;
        if (gpuUtil && sumArray(gpuUtil, t)) s.gpuUsage = static_cast<float>(std::min(t, 100.0));
        if (vramUsage && sumArray(vramUsage, t)) s.vramUsed = static_cast<uint64_t>(t);
    }

    void Nvidia(SensorSnapshot& s) {
        InitNvml();
        if (!nvDev) return;
        unsigned v = 0;
        if (nvTemp && nvTemp(nvDev, 0, &v) == 0) s.gpuTempC = static_cast<float>(v);
        if (nvPower && nvPower(nvDev, &v) == 0) s.gpuWatts = v / 1000.0f;
        if (nvClock && nvClock(nvDev, 0, &v) == 0) s.gpuMhz = static_cast<float>(v);
        if (nvClock && nvClock(nvDev, 2 /* NVML_CLOCK_MEM */, &v) == 0) s.gpuMemMhz = static_cast<float>(v);
        if (nvFan && nvFan(nvDev, &v) == 0) s.gpuFanPct = static_cast<float>(v);
        nvmlUtilization_t u{};
        if (nvUtil && nvUtil(nvDev, &u) == 0) s.gpuUsage = static_cast<float>(u.gpu);
        nvmlMemory_t m{};
        if (nvMem && nvMem(nvDev, &m) == 0) { s.vramUsed = m.used; s.vramTotal = m.total; }
    }

    // Per-core temperature labels: "Core 0", "Core #0", "Core0", "P-core 0", "E-core 8", "CPU Core #1".
    static int CoreIndex(const std::wstring& label, bool oneBased) {
        static const std::wregex re(L"^(?:CPU )?(?:[PE]-)?[Cc]ore\\s*#?\\s*(\\d+)$");
        std::wsmatch m;
        if (!std::regex_match(label, m, re)) return -1;
        return std::stoi(m[1].str()) - (oneBased ? 1 : 0);
    }

    bool HwInfo(SensorSnapshot& s, bool needGpu) {
        HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Global\\HWiNFO_SENS_SM2");
        if (!map) return false;
        bool ok = false;
        if (auto* base = static_cast<const uint8_t*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0))) {
            const auto* h = reinterpret_cast<const HwiHeader*>(base);
            if (h->signature == 0x53695748 /* 'HWiS' */ && h->readingSize >= sizeof(HwiReading) && h->sensorSize >= sizeof(HwiSensor)) {
                ok = true;
                s.externalSource = s.externalSource.empty() ? L"HWiNFO" : s.externalSource + L" + HWiNFO";
                for (DWORD i = 0; i < h->readingCount; ++i) {
                    const auto* r = reinterpret_cast<const HwiReading*>(base + h->readingOffset + static_cast<size_t>(i) * h->readingSize);
                    if (r->sensorIndex >= h->sensorCount) continue;
                    const auto* sn = reinterpret_cast<const HwiSensor*>(base + h->sensorOffset + static_cast<size_t>(r->sensorIndex) * h->sensorSize);
                    const std::wstring sensor = Widen(sn->nameOrig), label = Trim(Widen(r->labelOrig));
                    const float v = static_cast<float>(r->value);
                    const bool cpu = sensor.find(L"CPU [") != std::wstring::npos;
                    const bool gpu = sensor.find(L"GPU [") != std::wstring::npos;
                    if (cpu && r->type == kHwiTemp) {
                        if (s.cpuTempC < 0 && (label == L"CPU Package" || label == L"CPU (Tctl/Tdie)" || label == L"CPU Die (average)")) s.cpuTempC = v;
                        const int ci = CoreIndex(label, false);
                        if (ci >= 0 && ci < static_cast<int>(s.cores.size()) && s.cores[ci].tempC < 0) s.cores[ci].tempC = v;
                    } else if (cpu && r->type == kHwiPower && s.cpuWatts < 0 && label == L"CPU Package Power") {
                        s.cpuWatts = v;
                    } else if (gpu && needGpu && r->type == kHwiTemp && s.gpuTempC < 0 && label == L"GPU Temperature") {
                        s.gpuTempC = v;
                    } else if (gpu && needGpu && r->type == kHwiPower && s.gpuWatts < 0 &&
                               (label == L"GPU Power" || label == L"GPU Package Power" || label.rfind(L"Total Board Power", 0) == 0 ||
                                label == L"GPU ASIC Power")) {
                        s.gpuWatts = v;
                    } else if (gpu && needGpu && r->type == kHwiClock && s.gpuMhz < 0 && label == L"GPU Clock") {
                        s.gpuMhz = v;
                    } else if (gpu && r->type == kHwiTemp && s.gpuHotspotC < 0 && label.find(L"Hot Spot") != std::wstring::npos) {
                        s.gpuHotspotC = v;
                    } else if (gpu && r->type == kHwiTemp && s.gpuMemTempC < 0 && label.find(L"Memory Junction") != std::wstring::npos) {
                        s.gpuMemTempC = v;
                    } else if (gpu && r->type == kHwiUsage && s.gpuFanPct < 0 && label.find(L"Fan") != std::wstring::npos) {
                        s.gpuFanPct = v;
                    }
                }
            }
            UnmapViewOfFile(base);
        }
        CloseHandle(map);
        return ok;
    }

    bool Lhm(SensorSnapshot& s, bool needGpu) {
        const auto now = std::chrono::steady_clock::now();
        if (!lhm) {
            if (now < lhmRetry) return false;
            lhmRetry = now + std::chrono::seconds(10);
            ComPtr<IWbemLocator> loc;
            if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&loc)))) return false;
            BSTR ns = SysAllocString(L"ROOT\\LibreHardwareMonitor");
            const HRESULT hr = loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &lhm);
            SysFreeString(ns);
            if (FAILED(hr)) { lhm.Reset(); return false; }
            CoSetProxyBlanket(lhm.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                              RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
        }
        BSTR lang = SysAllocString(L"WQL");
        BSTR q = SysAllocString(L"SELECT Name, SensorType, Value, Parent FROM Sensor");
        ComPtr<IEnumWbemClassObject> en;
        const HRESULT hr = lhm->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en);
        SysFreeString(lang);
        SysFreeString(q);
        if (FAILED(hr)) { lhm.Reset(); return false; }
        bool any = false;
        for (;;) {
            ComPtr<IWbemClassObject> obj;
            ULONG got = 0;
            if (en->Next(1000, 1, &obj, &got) != S_OK || !got) break;
            any = true;
            auto str = [&](const wchar_t* prop) {
                VARIANT v;
                VariantInit(&v);
                std::wstring r;
                if (SUCCEEDED(obj->Get(prop, 0, &v, nullptr, nullptr)) && v.vt == VT_BSTR) r = v.bstrVal;
                VariantClear(&v);
                return r;
            };
            VARIANT val;
            VariantInit(&val);
            float value = -1;
            if (SUCCEEDED(obj->Get(L"Value", 0, &val, nullptr, nullptr))) {
                if (val.vt == VT_R4) value = val.fltVal;
                else if (val.vt == VT_R8) value = static_cast<float>(val.dblVal);
            }
            VariantClear(&val);
            const std::wstring name = str(L"Name"), type = str(L"SensorType"), parent = str(L"Parent");
            const bool cpu = parent.find(L"cpu") != std::wstring::npos;
            const bool gpu = parent.find(L"gpu") != std::wstring::npos;
            if (cpu && type == L"Temperature") {
                if (s.cpuTempC < 0 && (name == L"CPU Package" || name == L"Core (Tctl/Tdie)")) s.cpuTempC = value;
                const int ci = CoreIndex(name, true);
                if (ci >= 0 && ci < static_cast<int>(s.cores.size()) && s.cores[ci].tempC < 0) s.cores[ci].tempC = value;
            } else if (cpu && type == L"Power" && name == L"CPU Package" && s.cpuWatts < 0) {
                s.cpuWatts = value;
            } else if (gpu && needGpu && type == L"Temperature" && name == L"GPU Core" && s.gpuTempC < 0) {
                s.gpuTempC = value;
            } else if (gpu && needGpu && type == L"Power" && (name == L"GPU Package" || name == L"GPU Power") && s.gpuWatts < 0) {
                s.gpuWatts = value;
            } else if (gpu && type == L"Temperature" && name == L"GPU Hot Spot" && s.gpuHotspotC < 0) {
                s.gpuHotspotC = value;
            } else if (gpu && type == L"Temperature" && name.find(L"Memory Junction") != std::wstring::npos && s.gpuMemTempC < 0) {
                s.gpuMemTempC = value;
            } else if (gpu && type == L"Control" && name.find(L"Fan") != std::wstring::npos && s.gpuFanPct < 0) {
                s.gpuFanPct = value;
            }
        }
        if (any) s.externalSource = s.externalSource.empty() ? L"LibreHardwareMonitor" : s.externalSource + L" + LibreHardwareMonitor";
        return any;
    }
};

SensorReader::SensorReader() : impl_(new Impl) {}
SensorReader::~SensorReader() { delete impl_; }

void SensorReader::SetGpu(uint64_t luid, const std::wstring& name, uint32_t vendorId, uint64_t vramBytes) {
    impl_->gpuLuid = luid;
    impl_->gpuName = name;
    impl_->gpuVendor = vendorId;
    impl_->vramTotal = vramBytes;
}

SensorSnapshot SensorReader::Poll() {
    SensorSnapshot s;
    s.cpuName = impl_->cpuName;
    s.gpuName = impl_->gpuName;
    MEMORYSTATUSEX ms{sizeof(ms)};
    if (GlobalMemoryStatusEx(&ms)) {
        s.ramTotal = ms.ullTotalPhys;
        s.ramUsed = ms.ullTotalPhys - ms.ullAvailPhys;
    }
    impl_->CpuUsage(s);
    impl_->Pdh(s);
    impl_->Nvidia(s);
    if (s.vramTotal == 0) s.vramTotal = impl_->vramTotal;
    PawnReading pr;
    if (pawn::Read(pr)) {
        s.externalSource = L"PawnIO";
        s.cpuTempC = pr.packageTempC;
        s.cpuWatts = pr.packageWatts;
        s.cpuCoresWatts = pr.coresWatts;
        s.ccdTempC = pr.ccdTempC;
        for (size_t i = 0; i < pr.coreTempC.size() && i < s.cores.size(); ++i) s.cores[i].tempC = pr.coreTempC[i];
    }
    const bool needGpu = s.gpuTempC < 0;
    if (!impl_->HwInfo(s, needGpu)) impl_->Lhm(s, needGpu);
    return s;
}
