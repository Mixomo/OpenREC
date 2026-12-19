#include "pawnio.h"

#include "i18n.h"
#include "resource.h"

#include <windows.h>
#include <intrin.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <thread>

namespace {

// ------------------------------------------------------------------ shared memory block

constexpr uint32_t kMagic = 0x5750524F;   // "ORPW"
constexpr uint32_t kVersion = 1;
constexpr int kMaxCores = 256, kMaxCcds = 16;

struct Shared {
    uint32_t magic, version;
    volatile LONG seq;       // odd while the helper writes
    volatile LONG state;     // 0 starting, 1 running, 2 failed
    volatile LONG quit;      // set by OpenRec to stop the helper
    volatile ULONGLONG tick; // GetTickCount64() of the last update
    wchar_t error[192];
    wchar_t vendor[16];
    float pkgTemp, tjMax, pkgWatts, coresWatts;
    uint32_t coreCount, ccdCount;
    float coreTemp[kMaxCores];
    float ccdTemp[kMaxCcds];
};

std::wstring MappingName(DWORD pid) { return L"Local\\OpenRec.PawnIO." + std::to_wstring(pid); }

std::wstring PawnDir() {
    std::wstring d;
    PWSTR pf = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &pf))) d = pf;
    CoTaskMemFree(pf);
    return d + L"\\PawnIO";
}

// ------------------------------------------------------------------ CPU identification

enum class Vendor { Other, Intel, Amd };

struct CpuId {
    Vendor vendor = Vendor::Other;
    int family = 0, model = 0;
};

CpuId Identify() {
    CpuId c;
    int r[4];
    __cpuid(r, 0);
    char v[13];
    memcpy(v, &r[1], 4);
    memcpy(v + 4, &r[3], 4);
    memcpy(v + 8, &r[2], 4);
    v[12] = 0;
    if (!strcmp(v, "GenuineIntel")) c.vendor = Vendor::Intel;
    else if (!strcmp(v, "AuthenticAMD")) c.vendor = Vendor::Amd;
    __cpuid(r, 1);
    const int base = (r[0] >> 8) & 0xF;
    c.family = base == 0xF ? base + ((r[0] >> 20) & 0xFF) : base;
    c.model = (r[0] >> 4) & 0xF;
    if (base == 0x6 || base == 0xF) c.model |= ((r[0] >> 16) & 0xF) << 4;
    return c;
}

std::wstring CpuName() {
    std::wstring name;
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        wchar_t b[256];
        DWORD n = sizeof(b);
        if (RegQueryValueExW(k, L"ProcessorNameString", nullptr, nullptr, reinterpret_cast<BYTE*>(b), &n) == ERROR_SUCCESS) name = b;
        RegCloseKey(k);
    }
    return name;
}

// Physical cores in GetLogicalProcessorInformationEx order (the order sensors.cpp uses), each
// with the affinity of its first logical processor.
struct Core {
    WORD group = 0;
    KAFFINITY mask = 0;
};

std::vector<Core> PhysicalCores() {
    std::vector<Core> out;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    std::vector<uint8_t> buf(len);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()), &len))
        return out;
    for (DWORD off = 0; off < len;) {
        auto* e = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + off);
        Core c;
        c.group = e->Processor.GroupMask[0].Group;
        const KAFFINITY m = e->Processor.GroupMask[0].Mask;
        for (int b = 0; b < 64; ++b)
            if (m & (KAFFINITY(1) << b)) { c.mask = KAFFINITY(1) << b; break; }
        out.push_back(c);
        off += e->Size;
    }
    return out;
}

// Runs `f` on the given core (MSRs are per core).
template <class F>
bool OnCore(const Core& c, F&& f) {
    GROUP_AFFINITY ga{}, prev{};
    ga.Group = c.group;
    ga.Mask = c.mask;
    if (!SetThreadGroupAffinity(GetCurrentThread(), &ga, &prev)) return false;
    f();
    SetThreadGroupAffinity(GetCurrentThread(), &prev, nullptr);
    return true;
}

// ------------------------------------------------------------------ PawnIOLib

class PawnLib {
public:
    ~PawnLib() {
        if (h_ && close_) close_(h_);
        if (dll_) FreeLibrary(dll_);
    }

    bool Init(int resId, std::wstring& err) {
        const std::wstring path = PawnDir() + L"\\PawnIOLib.dll";
        dll_ = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!dll_) { err = trw(L"No se encontró PawnIOLib.dll (¿PawnIO instalado?)", L"PawnIOLib.dll not found (is PawnIO installed?)"); return false; }
        open_ = reinterpret_cast<decltype(open_)>(GetProcAddress(dll_, "pawnio_open"));
        load_ = reinterpret_cast<decltype(load_)>(GetProcAddress(dll_, "pawnio_load"));
        exec_ = reinterpret_cast<decltype(exec_)>(GetProcAddress(dll_, "pawnio_execute"));
        close_ = reinterpret_cast<decltype(close_)>(GetProcAddress(dll_, "pawnio_close"));
        if (!open_ || !load_ || !exec_ || !close_) { err = L"PawnIOLib.dll: API?"; return false; }
        HRESULT hr = open_(&h_);
        if (FAILED(hr)) {
            h_ = nullptr;
            err = hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)
                      ? trw(L"PawnIO necesita permisos de administrador", L"PawnIO needs administrator rights")
                      : trw(L"No se pudo abrir el driver PawnIO ", L"Could not open the PawnIO driver ") + Hex(hr);
            return false;
        }
        HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(resId), RT_RCDATA);
        HGLOBAL mem = res ? LoadResource(nullptr, res) : nullptr;
        const void* blob = mem ? LockResource(mem) : nullptr;
        if (!blob) { err = trw(L"Falta el recurso del módulo PawnIO", L"PawnIO module resource missing"); return false; }
        hr = load_(h_, static_cast<const UCHAR*>(blob), SizeofResource(nullptr, res));
        if (FAILED(hr)) {
            err = trw(L"El módulo PawnIO no admite este procesador ", L"The PawnIO module does not support this CPU ") + Hex(hr);
            return false;
        }
        return true;
    }

    bool Call(const char* fn, uint64_t in, uint64_t& out) {
        SIZE_T got = 0;
        ULONG64 i = in, o = 0;
        if (FAILED(exec_(h_, fn, &i, 1, &o, 1, &got)) || got < 1) return false;
        out = o;
        return true;
    }

private:
    static std::wstring Hex(HRESULT hr) {
        wchar_t b[16];
        swprintf(b, 16, L"0x%08X", static_cast<unsigned>(hr));
        return b;
    }

    HMODULE dll_ = nullptr;
    HANDLE h_ = nullptr;
    HRESULT(STDAPICALLTYPE* open_)(PHANDLE) = nullptr;
    HRESULT(STDAPICALLTYPE* load_)(HANDLE, const UCHAR*, SIZE_T) = nullptr;
    HRESULT(STDAPICALLTYPE* exec_)(HANDLE, PCSTR, const ULONG64*, SIZE_T, PULONG64, SIZE_T, PSIZE_T) = nullptr;
    HRESULT(STDAPICALLTYPE* close_)(HANDLE) = nullptr;
};

// ------------------------------------------------------------------ sensor reader (elevated)

class Reader {
public:
    ~Reader() {
        if (pciMutex_) CloseHandle(pciMutex_);
    }

    bool Init(std::wstring& err) {
        cpu_ = Identify();
        cores_ = PhysicalCores();
        if (cores_.empty()) { err = L"CPU topology?"; return false; }
        if (cores_.size() > kMaxCores) cores_.resize(kMaxCores);
        if (cpu_.vendor == Vendor::Intel) return InitIntel(err);
        if (cpu_.vendor == Vendor::Amd && cpu_.family >= 0x17 && cpu_.family <= 0x1A) return InitAmd(err);
        err = trw(L"Procesador no compatible con los módulos PawnIO incluidos", L"CPU not supported by the bundled PawnIO modules");
        return false;
    }

    void Sample(PawnReading& r) {
        const ULONGLONG now = GetTickCount64();
        const double dt = havePrev_ ? (now - lastTick_) / 1000.0 : 0;
        if (cpu_.vendor == Vendor::Intel) SampleIntel(r, dt);
        else SampleAmd(r, dt);
        lastTick_ = now;
        havePrev_ = true;
    }

private:
    uint64_t Msr(uint32_t index, bool* ok = nullptr) {
        uint64_t v = 0;
        const bool good = lib_.Call("ioctl_read_msr", index, v);
        if (ok) *ok = good;
        return good ? v : 0;
    }

    static double Watts(uint64_t cur, uint64_t prev, double unit, double dt) {
        const uint64_t delta = (cur - prev) & 0xFFFFFFFFull;   // 32-bit counters wrap
        return dt > 0.05 ? delta * unit / dt : -1;
    }

    // ---- Intel: IA32_THERM_STATUS per core, IA32_PACKAGE_THERM_STATUS, RAPL
    bool InitIntel(std::wstring& err) {
        if (!lib_.Init(IDR_PAWN_INTELMSR, err)) return false;
        OnCore(cores_[0], [&] {
            bool ok = false;
            const uint64_t t = Msr(0x1A2, &ok);   // MSR_TEMPERATURE_TARGET
            const int tj = static_cast<int>((t >> 16) & 0xFF);
            if (ok && tj >= 60 && tj <= 130) tjMax_ = static_cast<float>(tj);
            const uint64_t unit = Msr(0x606, &ok);   // MSR_RAPL_POWER_UNIT
            if (ok) energyUnit_ = 1.0 / static_cast<double>(1ull << ((unit >> 8) & 0x1F));
        });
        return true;
    }

    void SampleIntel(PawnReading& r, double dt) {
        r.vendor = L"Intel";
        r.tjMaxC = tjMax_;
        r.coreTempC.assign(cores_.size(), -1.0f);
        float hottest = -1;
        for (size_t i = 0; i < cores_.size(); ++i) {
            OnCore(cores_[i], [&] {
                bool ok = false;
                const uint64_t v = Msr(0x19C, &ok);   // IA32_THERM_STATUS
                if (ok && (v >> 31) & 1) r.coreTempC[i] = tjMax_ - static_cast<float>((v >> 16) & 0x7F);
            });
            hottest = std::max(hottest, r.coreTempC[i]);
        }
        OnCore(cores_[0], [&] {
            bool ok = false;
            const uint64_t pkg = Msr(0x1B1, &ok);   // IA32_PACKAGE_THERM_STATUS
            r.packageTempC = ok ? tjMax_ - static_cast<float>((pkg >> 16) & 0x7F) : hottest;
            if (energyUnit_ > 0) {
                bool okP = false, okC = false;
                const uint64_t e = Msr(0x611, &okP);    // MSR_PKG_ENERGY_STATUS
                const uint64_t c = Msr(0x639, &okC);    // MSR_PP0_ENERGY_STATUS (cores)
                if (okP && havePrev_) r.packageWatts = static_cast<float>(Watts(e, lastPkg_, energyUnit_, dt));
                if (okC && havePrev_) r.coresWatts = static_cast<float>(Watts(c, lastCores_, energyUnit_, dt));
                lastPkg_ = e;
                lastCores_ = c;
            }
        });
    }

    // ---- AMD Zen: SMN thermal registers, RAPL-style energy MSRs
    bool InitAmd(std::wstring& err) {
        if (!lib_.Init(IDR_PAWN_AMD17, err)) return false;
        pciMutex_ = CreateMutexW(nullptr, FALSE, L"Global\\Access_PCI");   // shared with HWiNFO, LHM, ...
        OnCore(cores_[0], [&] {
            bool ok = false;
            const uint64_t unit = Msr(0xC0010299, &ok);   // MSR_PWR_UNIT
            if (ok) energyUnit_ = 1.0 / static_cast<double>(1ull << ((unit >> 8) & 0x1F));
        });
        // Tctl reads higher than the die temperature on the first Ryzen "X" and Threadripper parts.
        const std::wstring n = CpuName();
        static const struct { const wchar_t* name; float offset; } kOffsets[] = {
            {L"1600X", 20}, {L"1700X", 20}, {L"1800X", 20}, {L"2700X", 10},
            {L"1900X", 27}, {L"1920X", 27}, {L"1950X", 27}, {L"2920X", 27}, {L"2950X", 27}, {L"2970WX", 27}, {L"2990WX", 27},
        };
        for (auto& o : kOffsets)
            if (n.find(o.name) != std::wstring::npos) tctlOffset_ = o.offset;
        // CCD temperature registers: Zen 2 / Zen 3 and Zen 4 / Zen 5 use different bases.
        const bool zen4plus = cpu_.family == 0x1A || (cpu_.family == 0x19 && (cpu_.model >= 0x60 || (cpu_.model >= 0x10 && cpu_.model < 0x20) ||
                                                                               cpu_.model >= 0xA0));
        if (zen4plus) ccdBase_ = 0x00059B08;
        else if (cpu_.family == 0x19 || (cpu_.family == 0x17 && cpu_.model >= 0x30)) ccdBase_ = 0x00059954;
        return true;
    }

    bool Smn(uint32_t addr, uint32_t& v) {
        uint64_t o = 0;
        if (!lib_.Call("ioctl_read_smn", addr, o)) return false;
        v = static_cast<uint32_t>(o);
        return true;
    }

    void SampleAmd(PawnReading& r, double dt) {
        r.vendor = L"AMD";
        const bool locked = pciMutex_ && WaitForSingleObject(pciMutex_, 100) == WAIT_OBJECT_0;
        uint32_t raw = 0;
        if (Smn(0x00059800, raw)) {   // THM_TCON_CUR_TMP
            float t = ((raw >> 21) & 0x7FF) / 8.0f;
            if (raw & (1u << 19)) t -= 49.0f;   // range select: -49..206 °C
            r.packageTempC = t - tctlOffset_;
        }
        if (ccdBase_) {
            for (int i = 0; i < 8; ++i) {
                uint32_t v = 0;
                if (Smn(ccdBase_ + i * 4, v) && (v & 0x800)) r.ccdTempC.push_back((v & 0x7FF) / 8.0f - 49.0f);
            }
        }
        if (locked) ReleaseMutex(pciMutex_);

        if (energyUnit_ > 0) {
            OnCore(cores_[0], [&] {
                bool ok = false;
                const uint64_t e = Msr(0xC001029B, &ok);   // MSR_PKG_ENERGY_STAT
                if (ok && havePrev_) r.packageWatts = static_cast<float>(Watts(e, lastPkg_, energyUnit_, dt));
                if (ok) lastPkg_ = e;
            });
            lastCoreEnergy_.resize(cores_.size(), 0);
            double sum = 0;
            bool any = false;
            for (size_t i = 0; i < cores_.size(); ++i) {
                OnCore(cores_[i], [&] {
                    bool ok = false;
                    const uint64_t e = Msr(0xC001029A, &ok);   // MSR_CORE_ENERGY_STAT
                    if (!ok) return;
                    if (havePrev_) {
                        const double w = Watts(e, lastCoreEnergy_[i], energyUnit_, dt);
                        if (w >= 0) { sum += w; any = true; }
                    }
                    lastCoreEnergy_[i] = e;
                });
            }
            if (any) r.coresWatts = static_cast<float>(sum);
        }
    }

    PawnLib lib_;
    CpuId cpu_;
    std::vector<Core> cores_;
    float tjMax_ = 100.0f;
    double energyUnit_ = 0;
    float tctlOffset_ = 0;
    uint32_t ccdBase_ = 0;
    HANDLE pciMutex_ = nullptr;
    bool havePrev_ = false;
    ULONGLONG lastTick_ = 0;
    uint64_t lastPkg_ = 0, lastCores_ = 0;
    std::vector<uint64_t> lastCoreEnergy_;
};

void Publish(Shared* sh, const PawnReading& r) {
    InterlockedIncrement(&sh->seq);   // odd: writing
    MemoryBarrier();
    wcsncpy_s(sh->vendor, r.vendor.c_str(), _TRUNCATE);
    sh->pkgTemp = r.packageTempC;
    sh->tjMax = r.tjMaxC;
    sh->pkgWatts = r.packageWatts;
    sh->coresWatts = r.coresWatts;
    sh->coreCount = static_cast<uint32_t>(std::min<size_t>(r.coreTempC.size(), kMaxCores));
    for (uint32_t i = 0; i < sh->coreCount; ++i) sh->coreTemp[i] = r.coreTempC[i];
    sh->ccdCount = static_cast<uint32_t>(std::min<size_t>(r.ccdTempC.size(), kMaxCcds));
    for (uint32_t i = 0; i < sh->ccdCount; ++i) sh->ccdTemp[i] = r.ccdTempC[i];
    sh->tick = GetTickCount64();
    MemoryBarrier();
    InterlockedIncrement(&sh->seq);   // even: done
}

// ------------------------------------------------------------------ OpenRec side

std::mutex g_mu;
HANDLE g_map = nullptr;
Shared* g_sh = nullptr;
HANDLE g_proc = nullptr;   // helper process
int g_launch = 0;          // 0 stopped, 1 waiting for UAC, 2 launched, 3 failed
std::wstring g_err;

bool CreateShared() {
    if (g_sh) return true;
    // Only this user (and administrators / SYSTEM, which the helper may run as) can open it.
    std::wstring sid;
    HANDLE tok = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        DWORD n = 0;
        GetTokenInformation(tok, TokenUser, nullptr, 0, &n);
        std::vector<uint8_t> b(n);
        if (n && GetTokenInformation(tok, TokenUser, b.data(), n, &n)) {
            LPWSTR s = nullptr;
            if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(b.data())->User.Sid, &s)) {
                sid = s;
                LocalFree(s);
            }
        }
        CloseHandle(tok);
    }
    if (sid.empty()) { g_err = L"TokenUser?"; return false; }
    const std::wstring sddl = L"D:P(A;;GA;;;" + sid + L")(A;;GA;;;BA)(A;;GA;;;SY)";
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) { g_err = L"SDDL?"; return false; }
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    g_map = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(Shared), MappingName(GetCurrentProcessId()).c_str());
    const DWORD e = GetLastError();
    LocalFree(sd);
    if (!g_map || e == ERROR_ALREADY_EXISTS) {   // someone else created it first: do not trust it
        if (g_map) CloseHandle(g_map);
        g_map = nullptr;
        g_err = L"CreateFileMapping";
        return false;
    }
    g_sh = static_cast<Shared*>(MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)));
    if (!g_sh) {
        CloseHandle(g_map);
        g_map = nullptr;
        g_err = L"MapViewOfFile";
        return false;
    }
    memset(g_sh, 0, sizeof(Shared));
    g_sh->magic = kMagic;
    g_sh->version = kVersion;
    return true;
}

bool HelperAlive() { return g_proc && WaitForSingleObject(g_proc, 0) == WAIT_TIMEOUT; }

} // namespace

namespace pawn {

bool Supported() {
#if defined(_M_X64) || defined(__x86_64__)
    static const bool ok = [] {
        USHORT proc = 0, native = 0;
        if (IsWow64Process2(GetCurrentProcess(), &proc, &native) && native != IMAGE_FILE_MACHINE_AMD64) return false;   // x64 emulation on ARM
        const CpuId c = Identify();
        return c.vendor == Vendor::Intel || (c.vendor == Vendor::Amd && c.family >= 0x17 && c.family <= 0x1A);
    }();
    return ok;
#else
    return false;
#endif
}

bool Installed() {
    const std::wstring d = PawnDir();
    return GetFileAttributesW((d + L"\\PawnIOLib.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
}

const wchar_t* InstallerUrl() { return L"https://github.com/namazso/PawnIO.Setup/releases/latest/download/PawnIO_setup.exe"; }

State GetState() {
    if (!Supported()) return State::Unsupported;
    std::lock_guard lock(g_mu);
    switch (g_launch) {
    case 1: return State::Starting;
    case 3: return State::Failed;
    case 2:
        if (g_sh && g_sh->state == 2) {
            g_err.assign(g_sh->error, wcsnlen(g_sh->error, std::size(g_sh->error)));
            return State::Failed;
        }
        if (!HelperAlive()) {
            DWORD code = 0;
            GetExitCodeProcess(g_proc, &code);
            g_err = trw(L"El proceso de sensores terminó (código ", L"The sensor process exited (code ") + std::to_wstring(code) + L")";
            return State::Failed;
        }
        return g_sh && g_sh->state == 1 ? State::Running : State::Starting;
    default:
        return Installed() ? State::Stopped : State::NotInstalled;
    }
}

std::wstring LastError() {
    std::lock_guard lock(g_mu);
    return g_err;
}

void Start() {
    if (!Supported() || !Installed()) return;
    std::lock_guard lock(g_mu);
    if (g_launch == 1 || (g_launch == 2 && HelperAlive() && g_sh && g_sh->state != 2)) return;
    if (g_proc) { CloseHandle(g_proc); g_proc = nullptr; }
    g_err.clear();
    if (!CreateShared()) { g_launch = 3; return; }
    g_sh->quit = 0;
    g_sh->state = 0;
    g_sh->tick = 0;
    g_sh->error[0] = 0;
    g_launch = 1;
    // ShellExecuteEx blocks while the UAC prompt is up: run it off the UI thread.
    std::thread([] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::wstring params = L"--sensor-helper " + std::to_wstring(GetCurrentProcessId());
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        sei.lpVerb = L"runas";
        sei.lpFile = exe;
        sei.lpParameters = params.c_str();
        sei.nShow = SW_HIDE;
        const BOOL ok = ShellExecuteExW(&sei);
        const DWORD e = GetLastError();
        {
            std::lock_guard lock(g_mu);
            if (ok && sei.hProcess) {
                g_proc = sei.hProcess;
                g_launch = 2;
            } else {
                g_err = e == ERROR_CANCELLED ? trw(L"Permiso de administrador cancelado", L"Administrator permission cancelled")
                                             : trw(L"No se pudo iniciar el proceso de sensores (error ", L"Could not start the sensor process (error ") +
                                                   std::to_wstring(e) + L")";
                g_launch = 3;
            }
        }
        CoUninitialize();
    }).detach();
}

void Stop() {
    std::lock_guard lock(g_mu);
    if (g_sh) g_sh->quit = 1;
    if (g_proc) {
        WaitForSingleObject(g_proc, 1500);
        CloseHandle(g_proc);
        g_proc = nullptr;
    }
    if (g_launch != 1) g_launch = 0;   // a pending UAC prompt finishes on its own thread
}

bool Read(PawnReading& r) {
    std::lock_guard lock(g_mu);
    if (g_launch != 2 || !g_sh || g_sh->state != 1) return false;
    for (int attempt = 0; attempt < 4; ++attempt) {
        const LONG s1 = g_sh->seq;
        if (s1 & 1) { YieldProcessor(); continue; }
        MemoryBarrier();
        PawnReading t;
        t.vendor.assign(g_sh->vendor, wcsnlen(g_sh->vendor, std::size(g_sh->vendor)));
        t.packageTempC = g_sh->pkgTemp;
        t.tjMaxC = g_sh->tjMax;
        t.packageWatts = g_sh->pkgWatts;
        t.coresWatts = g_sh->coresWatts;
        const uint32_t nc = std::min<uint32_t>(g_sh->coreCount, kMaxCores), nd = std::min<uint32_t>(g_sh->ccdCount, kMaxCcds);
        t.coreTempC.assign(g_sh->coreTemp, g_sh->coreTemp + nc);
        t.ccdTempC.assign(g_sh->ccdTemp, g_sh->ccdTemp + nd);
        const ULONGLONG tick = g_sh->tick;
        MemoryBarrier();
        if (g_sh->seq != s1) continue;
        if (GetTickCount64() - tick > 3000) return false;   // helper stuck or gone
        r = std::move(t);
        return true;
    }
    return false;
}

int RunHelper(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    const DWORD pid = wcstoul(argv[2], nullptr, 10);
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!parent) return 3;
    HANDLE map = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, MappingName(pid).c_str());
    if (!map) { CloseHandle(parent); return 4; }
    auto* sh = static_cast<Shared*>(MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Shared)));
    if (!sh || sh->magic != kMagic || sh->version != kVersion) {
        if (sh) UnmapViewOfFile(sh);
        CloseHandle(map);
        CloseHandle(parent);
        return 5;
    }
    SetLang(SystemLang());
    int rc = 0;
    Reader reader;
    std::wstring err;
    if (!reader.Init(err)) {
        wcsncpy_s(sh->error, err.c_str(), _TRUNCATE);
        InterlockedExchange(&sh->state, 2);
        rc = 6;
    } else {
        while (!sh->quit) {
            PawnReading r;
            reader.Sample(r);
            Publish(sh, r);
            InterlockedExchange(&sh->state, 1);
            if (WaitForSingleObject(parent, 500) != WAIT_TIMEOUT) break;   // OpenRec closed
        }
    }
    UnmapViewOfFile(sh);
    CloseHandle(map);
    CloseHandle(parent);
    return rc;
}

bool ReadOnce(PawnReading& r, std::wstring& error) {
    Reader reader;
    if (!reader.Init(error)) return false;
    reader.Sample(r);
    Sleep(500);
    r = PawnReading{};
    reader.Sample(r);
    return true;
}

} // namespace pawn
