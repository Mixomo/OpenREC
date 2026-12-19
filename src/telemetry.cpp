#include "i18n.h"
#include "telemetry.h"

#include <objbase.h>
#include <tlhelp32.h>
#include <evntcons.h>
#include <evntrace.h>

#include <algorithm>
#include <chrono>
#include <numeric>

namespace {

// Microsoft-Windows-DXGI and Microsoft-Windows-D3D9 providers, "Present start" events.
constexpr GUID kDxgiProvider = {0xCA11C036, 0x0102, 0x4A2D, {0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9}};
constexpr GUID kD3d9Provider = {0x783ACA0A, 0x790E, 0x4D7F, {0x84, 0x51, 0xAA, 0x85, 0x05, 0x11, 0xC6, 0xB9}};
// Microsoft-Windows-DxgKrnl, "Present" keyword: event 184 = a present reached the graphics kernel
// (any API, including frames a driver inserts).
constexpr GUID kDxgKrnlProvider = {0x802EC45A, 0x1E99, 0x4B83, {0x99, 0x20, 0x87, 0xC9, 0x82, 0x77, 0xBA, 0x9D}};
constexpr ULONGLONG kDxgKrnlPresentKeyword = 0x8000000;
constexpr USHORT kDxgKrnlPresent = 184;
constexpr USHORT kDxgiPresentStart = 42;
constexpr USHORT kD3d9PresentStart = 1;
constexpr wchar_t kSessionName[] = L"OpenRec-Presents";
constexpr int64_t kSecond = 10'000'000;   // 100 ns units

int64_t Now100ns() {
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return static_cast<int64_t>(c.QuadPart * (10'000'000.0 / f.QuadPart));
}

std::wstring ExeOf(DWORD pid) {
    std::wstring exe;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, path, &n)) {
            exe = path;
            exe = exe.substr(exe.find_last_of(L'\\') + 1);
        }
        CloseHandle(h);
    }
    return exe;
}

// Graphics API from the modules the process loaded, plus its architecture.
std::wstring ApiOf(DWORD pid) {
    std::wstring arch;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        USHORT procMachine = 0, nativeMachine = 0;
        using PFN = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
        auto isWow64Process2 = reinterpret_cast<PFN>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2"));
        if (isWow64Process2 && isWow64Process2(h, &procMachine, &nativeMachine)) {
            const USHORT m = procMachine == IMAGE_FILE_MACHINE_UNKNOWN ? nativeMachine : procMachine;
            arch = m == IMAGE_FILE_MACHINE_I386 ? L"x86" : m == IMAGE_FILE_MACHINE_ARM64 ? L"ARM64" : L"x64";
        }
        CloseHandle(h);
    }
    bool d3d12 = false, d3d11 = false, d3d9 = false, vk = false, gl = false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W me{sizeof(me)};
        for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
            const std::wstring n = me.szModule;
            if (!_wcsicmp(n.c_str(), L"d3d12.dll")) d3d12 = true;
            else if (!_wcsicmp(n.c_str(), L"d3d11.dll")) d3d11 = true;
            else if (!_wcsicmp(n.c_str(), L"d3d9.dll")) d3d9 = true;
            else if (!_wcsicmp(n.c_str(), L"vulkan-1.dll")) vk = true;
            else if (!_wcsicmp(n.c_str(), L"opengl32.dll")) gl = true;
        }
        CloseHandle(snap);
    }
    // Order matters: D3D12 / Vulkan games also load d3d11 (for DXGI interop, overlays).
    const wchar_t* api = d3d12 ? L"D3D12" : vk ? L"Vulkan" : d3d11 ? L"D3D11" : d3d9 ? L"D3D9" : gl ? L"OpenGL" : L"";
    std::wstring r = api;
    if (!arch.empty()) r += (r.empty() ? L"" : L" ") + arch;
    return r;
}

struct PropsBuffer {
    std::vector<uint8_t> mem;
    EVENT_TRACE_PROPERTIES* props;
    PropsBuffer() : mem(sizeof(EVENT_TRACE_PROPERTIES) + 1024, 0) {
        props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(mem.data());
        props->Wnode.BufferSize = static_cast<ULONG>(mem.size());
        props->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        props->Wnode.ClientContext = 1;   // QPC timestamps
        // EVENT_TRACE_USE_MS_FLUSH_TIMER (0x10): FlushTimer in milliseconds. With the default 1 s the
        // events reached OpenRec up to a second late and the panel lagged behind the game.
        props->LogFileMode = EVENT_TRACE_REAL_TIME_MODE | 0x10;
        props->BufferSize = 64;           // KB
        props->MinimumBuffers = 8;
        props->MaximumBuffers = 64;
        props->FlushTimer = 10;           // ms: worst-case delivery delay
        props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    }
};

} // namespace

struct Telemetry::Etw {
    TRACEHANDLE session = 0;
    TRACEHANDLE trace = INVALID_PROCESSTRACE_HANDLE;
    std::thread thread;
    double toTicks100ns = 1.0;
    Telemetry* owner = nullptr;

    static void WINAPI OnEvent(PEVENT_RECORD e) {
        auto* self = static_cast<Etw*>(e->UserContext);
        const USHORT id = e->EventHeader.EventDescriptor.Id;
        const bool kernel = IsEqualGUID(e->EventHeader.ProviderId, kDxgKrnlProvider) && id == kDxgKrnlPresent;
        const bool dxgi = IsEqualGUID(e->EventHeader.ProviderId, kDxgiProvider) && id == kDxgiPresentStart;
        const bool d3d9 = IsEqualGUID(e->EventHeader.ProviderId, kD3d9Provider) && id == kD3d9PresentStart;
        if (!kernel && !dxgi && !d3d9) return;
        self->owner->OnPresent(e->EventHeader.ProcessId,
                               static_cast<int64_t>(e->EventHeader.TimeStamp.QuadPart * self->toTicks100ns), kernel);
    }

    bool Start(Telemetry* t, std::wstring& error) {
        owner = t;
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        toTicks100ns = 10'000'000.0 / f.QuadPart;
        PropsBuffer pb;
        ULONG rc = StartTraceW(&session, kSessionName, pb.props);
        if (rc == ERROR_ALREADY_EXISTS) {   // left over from a crash
            PropsBuffer stop;
            ControlTraceW(0, kSessionName, stop.props, EVENT_TRACE_CONTROL_STOP);
            PropsBuffer again;
            rc = StartTraceW(&session, kSessionName, again.props);
        }
        if (rc != ERROR_SUCCESS) {
            error = rc == ERROR_ACCESS_DENIED
                        ? L"ETW not allowed: add your user to \"Performance Log Users\" or run as administrator"
                        : L"ETW session failed (" + std::to_wstring(rc) + L")";
            session = 0;
            return false;
        }
        EnableTraceEx2(session, &kDxgiProvider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0, 0, 0, nullptr);
        EnableTraceEx2(session, &kD3d9Provider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0, 0, 0, nullptr);
        EnableTraceEx2(session, &kDxgKrnlProvider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION,
                       kDxgKrnlPresentKeyword, 0, 0, nullptr);
        EVENT_TRACE_LOGFILEW lf{};
        lf.LoggerName = const_cast<LPWSTR>(kSessionName);
        lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
        lf.EventRecordCallback = OnEvent;
        lf.Context = this;
        trace = OpenTraceW(&lf);
        if (trace == INVALID_PROCESSTRACE_HANDLE) {
            error = trw(L"Falló ETW OpenTrace", L"ETW OpenTrace failed");
            Stop();
            return false;
        }
        thread = std::thread([this] { ProcessTrace(&trace, 1, nullptr, nullptr); });
        return true;
    }

    void Stop() {
        if (session) {
            PropsBuffer pb;
            ControlTraceW(session, nullptr, pb.props, EVENT_TRACE_CONTROL_STOP);
            session = 0;
        }
        if (trace != INVALID_PROCESSTRACE_HANDLE) {
            CloseTrace(trace);
            trace = INVALID_PROCESSTRACE_HANDLE;
        }
        if (thread.joinable()) thread.join();
    }
};

Telemetry::Telemetry() = default;
Telemetry::~Telemetry() { Stop(); }

void Telemetry::SetGpu(uint64_t luid, const std::wstring& name, uint32_t vendorId, uint64_t vramBytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    sensors_.SetGpu(luid, name, vendorId, vramBytes);
}

void Telemetry::SetTarget(DWORD pid) { target_ = pid; }

void Telemetry::Start() {
    if (running_) return;
    stop_ = false;
    etw_ = new Etw;
    std::wstring err;
    if (!etw_->Start(this, err)) {
        delete etw_;
        etw_ = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        etwStatus_ = err;
    }
    running_ = true;
    thread_ = std::thread([this] { Loop(); });
}

void Telemetry::Stop() {
    if (!running_) return;
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (etw_) {
        etw_->Stop();
        delete etw_;
        etw_ = nullptr;
    }
    running_ = false;
    std::lock_guard<std::mutex> lock(mutex_);
    presents_.clear();
    captureTimes_.clear();
}

std::wstring Telemetry::EtwStatus() {
    std::lock_guard<std::mutex> lock(mutex_);
    return etwStatus_;
}

void Telemetry::OnPresent(DWORD pid, int64_t t, bool kernel) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& q = kernel ? presents_[pid].kernel : presents_[pid].api;
    q.push_back(t);
    while (!q.empty() && q.front() < t - 60 * kSecond) q.pop_front();
}

void Telemetry::PushCaptureFrames(const std::vector<int64_t>& times) {
    if (times.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    for (int64_t t : times) captureTimes_.push_back(t);
    while (!captureTimes_.empty() && captureTimes_.front() < times.back() - 60 * kSecond) captureTimes_.pop_front();
}

void Telemetry::ResetSession() {
    std::lock_guard<std::mutex> lock(mutex_);
    sessionPid_ = 0;
    perSecond_.clear();
    lastSecond_ = 0;
    lastLows_ = 0;
}

OverlayData Telemetry::Snapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    return snapshot_;
}

// Must be called with mutex_ held.
FrameMetrics Telemetry::Compute(DWORD pid, int64_t now) {
    FrameMetrics m;
    const std::deque<int64_t>* src = nullptr;
    // ETW arrives a few ms late; an app counts as presenting if it did within the last 1.5 s.
    auto fresh = [&](const std::deque<int64_t>& q) { return q.size() >= 3 && q.back() > now - 15 * kSecond / 10; };
    auto inLast = [&](const std::deque<int64_t>& q) {
        size_t n = 0;
        for (auto it = q.rbegin(); it != q.rend() && *it > q.back() - kSecond; ++it) ++n;
        return n;
    };
    auto it = presents_.find(pid);
    if (pid && it != presents_.end()) {
        const Presents& pr = it->second;
        // The kernel sees every API (and driver-generated frames); DXGI covers the rest. Most frames wins.
        const bool k = fresh(pr.kernel), a = fresh(pr.api);
        if (k && a) src = inLast(pr.kernel) >= inLast(pr.api) ? &pr.kernel : &pr.api;
        else if (k) src = &pr.kernel;
        else if (a) src = &pr.api;
        if (src) {
            m.fromApp = true;
            m.app = exePid_ == pid ? exeName_ : (exePid_ = pid, exeName_ = ExeOf(pid));
        }
    }
    if (!src && !captureTimes_.empty() && captureTimes_.back() > now - 2 * kSecond) {
        src = &captureTimes_;
        m.app = !pid ? L"" : exePid_ == pid ? exeName_ : (exePid_ = pid, exeName_ = ExeOf(pid));
    }
    if (!src || src->size() < 3) return m;

    // Reference "now" is the newest event, so the ETW delivery delay does not lower the numbers.
    const int64_t last = src->back();
    size_t inLastSecond = 0;
    double lastSecondSum = 0;
    std::vector<float> recent;   // newest first
    recent.reserve(256);
    for (size_t i = src->size() - 1; i > 0; --i) {
        const int64_t t = (*src)[i];
        if (t <= last - kSecond && recent.size() >= 240) break;
        const float ms = static_cast<float>((t - (*src)[i - 1]) / 10'000.0);
        if (ms <= 0 || ms > 5000) continue;
        if (recent.size() < 240) recent.push_back(ms);
        if (t > last - kSecond) { ++inLastSecond; lastSecondSum += ms; }
    }
    if (recent.empty() || inLastSecond == 0) return m;
    m.valid = true;
    m.frameMs = static_cast<float>(lastSecondSum / inLastSecond);
    m.fps = m.frameMs > 0 ? 1000.0f / m.frameMs : 0;

    // Session statistics from one sample per second; restart when the measured app changes.
    if (pid != sessionPid_ || m.fromApp != sessionFromApp_) {
        sessionPid_ = pid;
        sessionFromApp_ = m.fromApp;
        perSecond_.clear();
        lastSecond_ = 0;
        lastLows_ = 0;
    }
    if (last - lastSecond_ >= kSecond) {
        perSecond_.push_back(m.fps);
        lastSecond_ = last;
    }
    if (!perSecond_.empty()) {
        m.avgFps = std::accumulate(perSecond_.begin(), perSecond_.end(), 0.0f) / perSecond_.size();
        m.minFps = *std::min_element(perSecond_.begin(), perSecond_.end());
        m.maxFps = *std::max_element(perSecond_.begin(), perSecond_.end());
    }
    // 1 % / 0.1 % lows over the whole window (up to 60 s): a sort, so only 4 times a second.
    if (now - lastLows_ >= kSecond / 4) {
        lastLows_ = now;
        std::vector<float> sorted;
        sorted.reserve(src->size());
        for (size_t i = 1; i < src->size(); ++i) {
            const float ms = static_cast<float>(((*src)[i] - (*src)[i - 1]) / 10'000.0);
            if (ms > 0 && ms <= 5000) sorted.push_back(ms);
        }
        if (!sorted.empty()) {
            std::sort(sorted.begin(), sorted.end());
            auto pct = [&](double p) { return sorted[std::min(sorted.size() - 1, static_cast<size_t>(sorted.size() * p))]; };
            low1_ = 1000.0f / pct(0.99);
            low01_ = 1000.0f / pct(0.999);
        }
    }
    m.low1 = low1_;
    m.low01 = low01_;
    m.history.assign(recent.rbegin(), recent.rend());   // oldest first
    return m;
}

void Telemetry::Loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int tick = 0;
    SensorSnapshot sensors;
    while (!stop_) {
        if (tick++ % 50 == 0) sensors = sensors_.Poll();   // 2 Hz: WMI / PDH are not free
        DWORD pid = target_;
        if (!pid) {
            if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &pid);
            if (pid == GetCurrentProcessId()) pid = 0;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const int64_t now = Now100ns();
            for (auto it = presents_.begin(); it != presents_.end();) {   // forget processes that stopped presenting
                auto stale = [&](const std::deque<int64_t>& q) { return q.empty() || q.back() < now - 60 * kSecond; };
                if (stale(it->second.api) && stale(it->second.kernel)) it = presents_.erase(it);
                else ++it;
            }
            snapshot_.frames = Compute(pid, now);
            snapshot_.sensors = sensors;
        }
        // API / architecture of the measured app (module list: refreshed every 5 s, outside the lock)
        if (pid && (pid != apiPid_ || Now100ns() - apiTime_ > 5 * kSecond)) {
            std::wstring api = ApiOf(pid);
            apiPid_ = pid;
            apiTime_ = Now100ns();
            std::lock_guard<std::mutex> lock(mutex_);
            api_ = api;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (pid && pid == apiPid_) snapshot_.frames.api = api_;
        }
        // ~100 updates a second: the on-screen panel redraws at the display's refresh rate
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CoUninitialize();
}
