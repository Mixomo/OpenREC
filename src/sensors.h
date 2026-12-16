// Hardware sensors for the metrics overlay.
//   Always available: CPU / GPU names, RAM, CPU usage per core, effective CPU clock (PDH),
//   GPU usage and VRAM (PDH, any vendor), NVIDIA GPU temperature / power / clock (NVML).
//   CPU package power, CPU and per-core temperatures need a kernel driver, so they are read from
//   the PawnIO sensor helper (pawnio.h) when it runs, otherwise from HWiNFO (shared memory,
//   "Shared Memory Support" enabled) or LibreHardwareMonitor (WMI).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct CoreSensor {
    std::wstring label;      // "P0", "E8", or "0"
    float usage = -1;        // percent, average of its logical processors
    float tempC = -1;
};

struct SensorSnapshot {
    std::wstring cpuName, gpuName;
    float cpuUsage = -1, cpuMhz = -1, cpuWatts = -1, cpuTempC = -1;
    float cpuMaxCoreUsage = -1;      // busiest logical processor
    float gpuUsage = -1, gpuMhz = -1, gpuWatts = -1, gpuTempC = -1;
    float gpuFanPct = -1, gpuHotspotC = -1, gpuMemTempC = -1, gpuMemMhz = -1;
    uint64_t vramUsed = 0, vramTotal = 0;
    uint64_t ramUsed = 0, ramTotal = 0;
    std::vector<CoreSensor> cores;   // physical cores
    float cpuCoresWatts = -1;        // cores only (PawnIO)
    std::vector<float> ccdTempC;     // AMD chiplets (PawnIO)
    std::wstring externalSource;     // "PawnIO", "HWiNFO", "LibreHardwareMonitor" or empty
};

class SensorReader {
public:
    SensorReader();
    ~SensorReader();
    // GPU to report (the one rendering the captured content): adapter LUID, name and PCI vendor id.
    void SetGpu(uint64_t luid, const std::wstring& name, uint32_t vendorId, uint64_t vramBytes);
    // Takes a new reading (call every ~0.5 s from one thread).
    SensorSnapshot Poll();

private:
    struct Impl;
    Impl* impl_;
};
