#include "hook_common.h"

#include <string>
#include <vector>

namespace hk {

gc::Header* volatile g_hdr = nullptr;
std::mutex g_mutex;
thread_local bool t_inside = false;

bool Wanted(const gc::Header& h);

namespace {

HANDLE g_frameEvent = nullptr;
void* g_owner = nullptr;          // what is being captured (swap chain, window ...), identity only
ULONGLONG g_ownerSeen = 0;
uint32_t g_session = 0;
std::atomic<uint32_t> g_holding{0};   // bit per path that holds resources
std::vector<HANDLE> g_retired;
std::atomic<bool> g_started{false};

void ReleaseAll() {
    ReleaseDxgi();
    ReleaseGl();
    ReleaseVk();
    ReleaseD9();
}

// ---- handle push (games running as administrator) ----
HANDLE g_consumer = nullptr;
DWORD g_consumerPid = 0;

void TryPush() {
    gc::Header& hd = *g_hdr;
    if (!hd.wantPush) return;
    const uint32_t gen = hd.generation;
    if (!gen || hd.pushGeneration == gen || hd.pushGeneration != hd.pushAck) return;   // done, or one still outstanding
    if (g_consumerPid != hd.consumerPid || !g_consumer) {
        if (g_consumer) CloseHandle(g_consumer);
        g_consumerPid = hd.consumerPid;
        g_consumer = OpenProcess(PROCESS_DUP_HANDLE, FALSE, g_consumerPid);
        if (!g_consumer) return;
    }
    auto dup = [&](uint64_t v) -> uint64_t {
        HANDLE out = nullptr;
        if (!v || !DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(static_cast<uintptr_t>(v)), g_consumer, &out, 0, FALSE,
                                   DUPLICATE_SAME_ACCESS))
            return 0;
        return reinterpret_cast<uintptr_t>(out);
    };
    hd.pushedFence = dup(hd.fenceHandle);
    for (uint32_t i = 0; i < gc::kSlots; ++i) hd.pushedSlot[i] = dup(hd.slotHandle[i]);
    MemoryBarrier();
    hd.pushGeneration = gen;
}

// Hooks in while OpenREC wants frames, out once nothing is held (see hook_common.h).
DWORD WINAPI WatchThread(LPVOID) {
    bool hooked = true;   // InitThread put them in
    for (;;) {
        Sleep(100);
        ServiceDxgiLeftovers();
        gc::Header* h = g_hdr;
        if (!h) continue;
        const bool want = Wanted(*h) || h->state == gc::kWaiting;
        if (want && !hooked) {
            SetDxgiHooks(true);
            SetGlHooks(true);
            hooked = true;
        } else if (!want && hooked && !g_holding.load() && !GlReleasePending()) {
            SetDxgiHooks(false);
            SetGlHooks(false);
            hooked = false;
        }
    }
}

DWORD WINAPI InitThread(LPVOID) {
    wchar_t name[64];
    const DWORD pid = GetCurrentProcessId();
    gc::MappingName(name, 64, pid);
    HANDLE map = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
    if (!map) {
        g_started = false;   // loaded as a Vulkan layer before any recording: PollStart retries
        return 1;
    }
    auto* hdr = static_cast<gc::Header*>(MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(gc::Header)));
    if (!hdr) return 1;
    gc::FrameEventName(name, 64, pid);
    g_frameEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
    hdr->colorSpace = 0xFFFFFFFF;
    bool ok = InstallDxgiHooks();
    if (GetModuleHandleW(L"opengl32.dll")) ok = InstallGlHooks() || ok;
    if (GetModuleHandleW(L"d3d9.dll")) ok = InstallD3D9Hooks() || ok;
    g_hdr = hdr;   // the mapping stays open for the life of the process (a later recording reuses it)
    if (!ok && !GetModuleHandleW(L"vulkan-1.dll")) SetError(L"Could not hook Direct3D / OpenGL presentation");
    if (HANDLE t = CreateThread(nullptr, 0, WatchThread, nullptr, 0, nullptr)) CloseHandle(t);
    return 0;
}

void StartInit() {
    bool expected = false;
    if (g_started.compare_exchange_strong(expected, true))
        if (HANDLE t = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr)) CloseHandle(t);
}

// Anti-cheat ships next to the game: when it is there the hook refuses to load at all (it may be
// loaded as a Vulkan layer into any Vulkan program the user starts).
bool ProtectedProcess() {
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) return false;
    std::wstring dir = path;
    dir = dir.substr(0, dir.find_last_of(L'\\') + 1);
    for (const wchar_t* sub : {L"EasyAntiCheat", L"BattlEye", L"..\\EasyAntiCheat", L"..\\BattlEye", L"..\\..\\EasyAntiCheat",
                               L"..\\..\\BattlEye", L"EAAntiCheat", L"..\\EAAntiCheat"}) {
        const DWORD a = GetFileAttributesW((dir + sub).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return true;
    }
    for (const wchar_t* m : {L"EasyAntiCheat_EOS.dll", L"EasyAntiCheat_x64.dll", L"EasyAntiCheat_x86.dll", L"BEClient_x64.dll",
                             L"BEClient.dll", L"vgk.sys", L"xigncode.dll"})
        if (GetModuleHandleW(m)) return true;
    return false;
}

} // namespace

DXGI_FORMAT ShareableFormat(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return f;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

void SetError(const wchar_t* msg) {
    if (!g_hdr) return;
    wcsncpy_s(g_hdr->error, msg, _TRUNCATE);
    g_hdr->state = gc::kFailed;
}

void SetColorSpace(uint32_t cs) {
    if (g_hdr) g_hdr->colorSpace = cs;
}

void RetireHandles(HANDLE fence, const HANDLE* tex) {
    for (HANDLE h : g_retired) CloseHandle(h);
    g_retired.clear();
    if (fence) g_retired.push_back(fence);
    for (uint32_t i = 0; tex && i < gc::kSlots; ++i)
        if (tex[i]) g_retired.push_back(tex[i]);
}

LUID DeviceLuid(ID3D11Device* dev) {
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> ad;
    DXGI_ADAPTER_DESC d{};
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&ad))) ad->GetDesc(&d);
    return d.AdapterLuid;
}

bool CreateD11Set(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt, D11Set& s) {
    ReleaseD11Set(s);
    ComPtr<ID3D11DeviceContext> ctx;
    dev->GetImmediateContext(&ctx);
    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&s.dev))) || FAILED(ctx.As(&s.ctx))) {
        SetError(L"Direct3D 11.4 (Windows 10 1703) needed");
        ReleaseD11Set(s);
        return false;
    }
    if (FAILED(s.dev->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&s.fence))) ||
        FAILED(s.fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &s.fenceHandle))) {
        SetError(L"Could not create the shared fence");
        ReleaseD11Set(s);
        return false;
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    for (uint32_t i = 0; i < gc::kSlots; ++i) {
        ComPtr<IDXGIResource1> r;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &s.tex[i])) || FAILED(s.tex[i].As(&r)) ||
            FAILED(r->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &s.texHandle[i]))) {
            SetError(L"Could not create the shared textures");
            ReleaseD11Set(s);
            return false;
        }
    }
    s.w = w;
    s.h = h;
    s.fmt = fmt;
    s.value = 0;
    return true;
}

void ReleaseD11Set(D11Set& s) {
    if (s.fenceHandle || s.texHandle[0]) RetireHandles(s.fenceHandle, s.texHandle);
    s = D11Set{};
}

void Publish(uint32_t api, UINT w, UINT h, DXGI_FORMAT fmt, LUID luid, HANDLE fence, const HANDLE* tex) {
    gc::Header& hd = *g_hdr;
    hd.api = api;
    hd.width = w;
    hd.height = h;
    hd.format = fmt;
    hd.luidLow = luid.LowPart;
    hd.luidHigh = luid.HighPart;
    hd.fenceHandle = reinterpret_cast<uint64_t>(fence);
    for (uint32_t i = 0; i < gc::kSlots; ++i) {
        hd.slotHandle[i] = reinterpret_cast<uint64_t>(tex[i]);
        hd.slotFence[i] = 0;
    }
    MemoryBarrier();
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&hd.generation));
    TryPush();
}

void Publish(uint32_t api, const D11Set& s) { Publish(api, s.w, s.h, s.fmt, DeviceLuid(s.dev.Get()), s.fenceHandle, s.texHandle); }

uint32_t NextSlot() { return (g_hdr->latestSlot + 1) % gc::kSlots; }

void FrameDone(uint32_t slot, uint64_t value, int64_t presentQpc) {
    gc::Header& hd = *g_hdr;
    // test only: publish fence values the GPU never reaches (OpenREC must not hang on them)
    static const bool stuckTest = GetEnvironmentVariableW(L"OPENREC_GC_TEST_STUCK_FENCE", nullptr, 0) > 0;
    if (stuckTest) value += 1000000;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (presentQpc) t.QuadPart = presentQpc;   // copied later than its Present (Direct3D 9)
    hd.slotFence[slot] = value;
    hd.slotQpc[slot] = t.QuadPart;
    hd.times[hd.frames % gc::kTimes] = t.QuadPart;
    MemoryBarrier();
    hd.latestSlot = slot;
    hd.frames = hd.frames + 1;
    hd.state = gc::kCapturing;
    TryPush();
    if (g_frameEvent) SetEvent(g_frameEvent);
}

bool RestoreSlot(void** vt, int slot, void* fn, void* orig) {
    if (!orig || vt[slot] != fn) return false;
    DWORD old = 0;
    if (!VirtualProtect(&vt[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    const bool done = InterlockedCompareExchangePointer(&vt[slot], orig, fn) == fn;
    VirtualProtect(&vt[slot], sizeof(void*), old, &old);
    FlushInstructionCache(GetCurrentProcess(), &vt[slot], sizeof(void*));
    return done;
}

bool PatchSlot(void** vt, int slot, void* fn, void** orig) {
    DWORD old = 0;
    if (!VirtualProtect(&vt[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    *orig = vt[slot];
    InterlockedExchangePointer(&vt[slot], fn);
    VirtualProtect(&vt[slot], sizeof(void*), old, &old);
    FlushInstructionCache(GetCurrentProcess(), &vt[slot], sizeof(void*));
    return true;
}

ComPtr<ID3D11Device> CreateDeviceOn(const LUID* luid, UINT vendorId) {
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> pick;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        ComPtr<IDXGIAdapter1> byVendor;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> a;
            if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 d{};
            a->GetDesc1(&d);
            if (luid && d.AdapterLuid.LowPart == luid->LowPart && d.AdapterLuid.HighPart == luid->HighPart) { pick = a; break; }
            if (!byVendor && vendorId && d.VendorId == vendorId) byVendor = a;
        }
        if (!pick) pick = byVendor;
    }
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    ComPtr<ID3D11Device> dev;
    D3D11CreateDevice(pick.Get(), pick ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                      levels, 2, D3D11_SDK_VERSION, &dev, nullptr, nullptr);
    return dev;
}

bool Wanted(const gc::Header& h) { return h.magic == gc::kMagic && !h.stop && GetTickCount64() - h.heartbeat < 3000; }

bool Idle() {
    gc::Header* h = g_hdr;
    if (!h) return true;
    return !Wanted(*h) && !g_holding.load() && h->state != gc::kWaiting;
}

void SetHolding(Path path, bool holding) {
    const uint32_t bit = 1u << static_cast<int>(path);
    if (holding) g_holding |= bit;
    else g_holding &= ~bit;
}

bool Admit(Path, void* id, HWND window) {
    gc::Header& hd = *g_hdr;
    const ULONGLONG now = GetTickCount64();
    if (!Wanted(hd)) {
        ReleaseAll();
        g_owner = nullptr;
        if (hd.state != gc::kFailed) hd.state = gc::kIdle;
        return false;
    }
    const uint32_t session = hd.session;
    if (session != g_session) {   // a new recording: new textures, new handles
        ReleaseAll();
        g_session = session;
        g_owner = nullptr;
        hd.frames = 0;
        hd.latestSlot = gc::kSlots - 1;
        hd.error[0] = 0;
        hd.hookSession = session;
        hd.state = gc::kWaiting;
    }
    if (hd.state == gc::kFailed) return false;
    // Only the target window (a child window counts: emulators render into one).
    if (hd.targetHwnd && (!window || GetAncestor(window, GA_ROOT) != reinterpret_cast<HWND>(static_cast<uintptr_t>(hd.targetHwnd))))
        return false;
    // One source at a time; another one takes over when the current one is quiet for 1 s.
    if (g_owner && g_owner != id && now - g_ownerSeen < 1000) return false;
    if (g_owner != id) {
        ReleaseAll();
        g_owner = id;
    }
    g_ownerSeen = now;
    return true;
}

void PollStart() {
    if (g_hdr || g_started) return;
    static std::atomic<ULONGLONG> last{0};
    const ULONGLONG now = GetTickCount64();
    if (now - last < 500) return;
    last = now;
    wchar_t name[64];
    gc::MappingName(name, 64, GetCurrentProcessId());
    if (HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, name)) {
        CloseHandle(m);
        StartInit();
    }
}

bool ProtectedProcessCheck() { return ProtectedProcess(); }
void StartInitFromMain() { StartInit(); }

} // namespace hk

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        if (hk::ProtectedProcessCheck()) return FALSE;
        DisableThreadLibraryCalls(inst);
        HMODULE self = nullptr;   // pinned: never unloaded while hooks point into it
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&DllMain), &self);
        hk::StartInitFromMain();
    }
    return TRUE;
}
