// CPU temperatures and power through the PawnIO driver (https://pawnio.eu), without HWiNFO.
//
// PawnIO only accepts administrators, while OpenRec runs as a normal user. So OpenRec starts a copy
// of itself elevated ("OpenREC.exe --sensor-helper <pid>", one UAC prompt) that loads the signed
// PawnIO modules embedded in the exe (IntelMSR / AMDFamily17, read functions only), reads the
// sensors twice a second and publishes them in a shared-memory block that only the user who
// started it (and administrators) can open. The helper exits with OpenRec.
//
// Intel: per-core temperature (IA32_THERM_STATUS vs TjMax), package temperature, package and core
// power (RAPL). AMD Ryzen (Zen 1-5): Tctl/Tdie and CCD temperatures (SMN), package and core power.
// 64-bit builds only (PawnIO has no 32-bit modules).
#pragma once

#include <string>
#include <vector>

struct PawnReading {
    std::wstring vendor;               // "Intel" / "AMD"
    float packageTempC = -1;           // Intel: package; AMD: Tctl/Tdie
    float tjMaxC = -1;                 // Intel only
    float packageWatts = -1, coresWatts = -1;
    std::vector<float> coreTempC;      // per physical core (Intel), same order as GetLogicalProcessorInformationEx
    std::vector<float> ccdTempC;       // AMD: one per chiplet
};

namespace pawn {

enum class State {
    Unsupported,    // 32-bit build or CPU without a module
    NotInstalled,   // PawnIO driver missing
    Stopped,
    Starting,       // waiting for the UAC prompt / first reading
    Running,
    Failed,         // see LastError()
};

State GetState();
std::wstring LastError();
bool Installed();
bool Supported();
const wchar_t* InstallerUrl();

// Starts the elevated helper (shows the UAC prompt; returns at once, the prompt runs on a thread).
void Start();
void Stop();
// Latest reading; false when the helper is not running or its data is stale.
bool Read(PawnReading& r);

// Entry point of "OpenREC.exe --sensor-helper <pid>".
int RunHelper(int argc, wchar_t** argv);
// Reads once in this process (it must be elevated): used by the self-test.
bool ReadOnce(PawnReading& r, std::wstring& error);

} // namespace pawn
