// CPU detection and the process CPU policy.
//
// Recording is mostly GPU work (capture, colour conversion and encoding run on the GPU), so what
// matters on the CPU side is *where* and *how fast* OpenRec's threads run next to a game:
//  - Windows 11 may run a background app with "EcoQoS" (low clocks / efficiency cores) once its
//    window is hidden. OpenRec opts out, so frames are never late because the tray app was throttled.
//  - On Ryzen CPUs with several CCDs (each with its own L3 cache), OpenRec keeps its threads on the
//    CCD a game uses least: the non-V-Cache CCD on X3D parts, the last CCD otherwise. The game keeps
//    its L3 cache and OpenRec never pays cross-CCD latency between its own threads.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct CpuTopology {
    std::wstring name;
    std::wstring vendor;            // "AMD", "Intel" or the CPUID string
    int family = 0, model = 0;
    int cores = 0, threads = 0;
    int pCores = 0, eCores = 0;     // hybrid Intel; pCores == cores otherwise
    int l3Groups = 0;               // CCDs / CCXs with their own L3 (1 on most Intel / monolithic CPUs)
    std::vector<uint32_t> l3KB;     // per L3 group
    bool x3d = false;               // one L3 group is much larger (3D V-Cache)
    bool sse41 = false, avx = false, avx2 = false, avx512 = false;
    std::wstring Arch() const;      // "Zen 4", "Zen 3", "Alder Lake / Raptor Lake", ...
    std::wstring Simd() const;      // "AVX-512", "AVX2", ...
};

CpuTopology DetectCpu();

// Applies (enable) or clears the policy for this process. Returns a one-line description of what
// was done, in the current language.
std::wstring ApplyCpuTuning(bool enable, const CpuTopology& cpu);
