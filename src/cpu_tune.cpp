#include "cpu_tune.h"

#include "i18n.h"

#include <windows.h>
#include <intrin.h>
#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <map>

namespace {

std::wstring Trim(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && iswspace(s[i])) ++i;
    return s.substr(i);
}

template <class F>
void ForEachLpi(LOGICAL_PROCESSOR_RELATIONSHIP rel, F&& f) {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(rel, nullptr, &len);
    std::vector<uint8_t> buf(len);
    if (!len || !GetLogicalProcessorInformationEx(rel, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()), &len)) return;
    for (DWORD off = 0; off < len;) {
        auto* e = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + off);
        f(*e);
        off += e->Size;
    }
}

struct CpuSet {
    ULONG id;
    WORD group;
    BYTE lp;
    BYTE llc;
};

std::vector<CpuSet> CpuSets() {
    std::vector<CpuSet> out;
    ULONG len = 0;
    GetSystemCpuSetInformation(nullptr, 0, &len, GetCurrentProcess(), 0);
    std::vector<uint8_t> buf(len);
    if (!len || !GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buf.data()), len, &len, GetCurrentProcess(), 0))
        return out;
    for (ULONG off = 0; off < len;) {
        auto* e = reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buf.data() + off);
        if (e->Type == CpuSetInformation) out.push_back({e->CpuSet.Id, e->CpuSet.Group, e->CpuSet.LogicalProcessorIndex, e->CpuSet.LastLevelCacheIndex});
        off += e->Size;
    }
    return out;
}

// L3 size (KB) of the cache containing a logical processor.
uint32_t L3For(WORD group, BYTE lp) {
    uint32_t kb = 0;
    ForEachLpi(RelationCache, [&](const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX& e) {
        if (e.Cache.Level != 3 || kb) return;
        const GROUP_AFFINITY& m = e.Cache.GroupMask;   // GroupCount > 1 only for caches spanning groups (not on desktop CPUs)
        if (m.Group == group && (m.Mask & (KAFFINITY(1) << lp))) kb = e.Cache.CacheSize / 1024;
    });
    return kb;
}

} // namespace

std::wstring CpuTopology::Arch() const {
    if (vendor == L"AMD") {
        if (family == 0x17) return model >= 0x30 ? L"Zen 2" : model >= 0x08 ? L"Zen+" : L"Zen";
        if (family == 0x19) {
            if ((model >= 0x10 && model < 0x20) || (model >= 0x60 && model < 0x80)) return L"Zen 4";
            if (model >= 0xA0) return L"Zen 4c";
            return L"Zen 3";
        }
        if (family == 0x1A) return L"Zen 5";
        return L"";
    }
    if (vendor == L"Intel" && family == 6) {
        switch (model) {
        case 0x97: case 0x9A: return L"Alder Lake";
        case 0xB7: case 0xBA: case 0xBF: return L"Raptor Lake";
        case 0xAA: case 0xAC: return L"Meteor Lake";
        case 0xC5: case 0xC6: return L"Arrow Lake";
        case 0xBD: return L"Lunar Lake";
        case 0xA7: return L"Rocket Lake";
        case 0x8C: case 0x8D: return L"Tiger Lake";
        case 0xA5: case 0xA6: return L"Comet Lake";
        case 0x9E: return L"Coffee Lake";
        default: return L"";
        }
    }
    return L"";
}

std::wstring CpuTopology::Simd() const {
    if (avx512) return L"AVX-512";
    if (avx2) return L"AVX2";
    if (avx) return L"AVX";
    if (sse41) return L"SSE4.1";
    return L"SSE2";
}

CpuTopology DetectCpu() {
    CpuTopology c;
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        wchar_t b[256];
        DWORD n = sizeof(b);
        if (RegQueryValueExW(k, L"ProcessorNameString", nullptr, nullptr, reinterpret_cast<BYTE*>(b), &n) == ERROR_SUCCESS) c.name = Trim(b);
        RegCloseKey(k);
    }
    int r[4];
    __cpuid(r, 0);
    const int maxLeaf = r[0];
    char v[13];
    memcpy(v, &r[1], 4);
    memcpy(v + 4, &r[3], 4);
    memcpy(v + 8, &r[2], 4);
    v[12] = 0;
    c.vendor = !strcmp(v, "AuthenticAMD") ? L"AMD" : !strcmp(v, "GenuineIntel") ? L"Intel" : std::wstring(v, v + strlen(v));
    __cpuid(r, 1);
    const int base = (r[0] >> 8) & 0xF;
    c.family = base == 0xF ? base + ((r[0] >> 20) & 0xFF) : base;
    c.model = (r[0] >> 4) & 0xF;
    if (base == 0x6 || base == 0xF) c.model |= ((r[0] >> 16) & 0xF) << 4;
    c.sse41 = (r[2] >> 19) & 1;
    const bool osxsave = (r[2] >> 27) & 1;
    const unsigned long long xcr0 = osxsave ? _xgetbv(0) : 0;
    c.avx = ((r[2] >> 28) & 1) && (xcr0 & 0x6) == 0x6;
    if (maxLeaf >= 7) {
        __cpuidex(r, 7, 0);
        c.avx2 = c.avx && ((r[1] >> 5) & 1);
        c.avx512 = c.avx && ((r[1] >> 16) & 1) && (xcr0 & 0xE6) == 0xE6;
    }

    int maxEff = 0;
    std::vector<int> effs;
    ForEachLpi(RelationProcessorCore, [&](const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX& e) {
        ++c.cores;
        for (WORD g = 0; g < e.Processor.GroupCount; ++g) c.threads += std::popcount(static_cast<uint64_t>(e.Processor.GroupMask[g].Mask));
        effs.push_back(e.Processor.EfficiencyClass);
        maxEff = std::max<int>(maxEff, e.Processor.EfficiencyClass);
    });
    for (int e : effs) (e == maxEff ? c.pCores : c.eCores) += 1;
    if (maxEff == 0) { c.pCores = c.cores; c.eCores = 0; }

    ForEachLpi(RelationCache, [&](const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX& e) {
        if (e.Cache.Level == 3 && (e.Cache.Type == CacheUnified || e.Cache.Type == CacheData)) c.l3KB.push_back(e.Cache.CacheSize / 1024);
    });
    c.l3Groups = static_cast<int>(c.l3KB.size());
    if (c.l3KB.size() > 1) {
        const auto [mn, mx] = std::minmax_element(c.l3KB.begin(), c.l3KB.end());
        c.x3d = *mx >= *mn * 2;
    }
    return c;
}

std::wstring ApplyCpuTuning(bool enable, const CpuTopology& cpu) {
    // 1. EcoQoS: opt out of execution-speed throttling (or give the decision back to Windows).
    PROCESS_POWER_THROTTLING_STATE st{};
    st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    st.ControlMask = enable ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
    st.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof(st));

    if (!enable) {
        SetProcessDefaultCpuSets(GetCurrentProcess(), nullptr, 0);
        return trw(L"Optimización de CPU desactivada: Windows decide dónde corre OpenREC.",
                   L"CPU optimisation off: Windows decides where OpenREC runs.");
    }

    // 2. Multi-CCD Ryzen: keep OpenRec on one L3 group, the one a game uses least.
    std::wstring what = trw(L"Sin limitación de energía en segundo plano (EcoQoS desactivado)",
                            L"No background power throttling (EcoQoS off)");
    if (cpu.vendor == L"AMD") {
        const std::vector<CpuSet> sets = CpuSets();
        std::map<BYTE, std::vector<const CpuSet*>> byLlc;
        for (const auto& s : sets) byLlc[s.llc].push_back(&s);
        if (byLlc.size() > 1) {
            BYTE target = byLlc.rbegin()->first;   // last CCD: games favour CCD0 (preferred cores)
            if (cpu.x3d) {                          // X3D: the CCD with the smaller L3 (the game wants the V-Cache one)
                uint32_t smallest = UINT32_MAX;
                for (const auto& [llc, list] : byLlc) {
                    const uint32_t kb = L3For(list.front()->group, list.front()->lp);
                    if (kb && kb < smallest) { smallest = kb; target = llc; }
                }
            }
            const auto& chosen = byLlc[target];
            if (chosen.size() >= 4) {
                std::vector<ULONG> ids;
                for (const auto* s : chosen) ids.push_back(s->id);
                if (SetProcessDefaultCpuSets(GetCurrentProcess(), ids.data(), static_cast<ULONG>(ids.size()))) {
                    int index = 0;
                    for (const auto& kv : byLlc) {
                        if (kv.first == target) break;
                        ++index;
                    }
                    what += trw(L"; hilos de OpenREC en el CCD ", L"; OpenREC threads on CCD ") + std::to_wstring(index) + L" (" +
                            std::to_wstring(ids.size()) + trw(L" hilos", L" threads") +
                            (cpu.x3d ? trw(L", fuera del CCD con 3D V-Cache", L", away from the 3D V-Cache CCD") : L"") + L")";
                }
            }
        }
    }
    return what + L".";
}
