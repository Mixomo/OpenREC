// Direct3D 9 path: IDirect3DDevice9::Present / Reset, IDirect3DDevice9Ex::PresentEx / ResetEx and
// IDirect3DSwapChain9::Present are detoured (Microsoft Detours) at their code, found through dummy devices:
// Direct3D 9 gives every device its own copy of the vtable, so patching a vtable would miss the game's.
// Reset / ResetEx release our D3DPOOL_DEFAULT objects first, so they never make a device reset fail.
//
// Direct3D 9 has no shared fences and no NT handles. Each Present StretchRects the back buffer (resolving
// MSAA, converting 16-bit and 10-bit formats) into a ring entry and issues an event query; once the query
// completes (checked at later Presents, so the game never waits), a D3D11 device the hook opens on the
// same GPU puts that frame into the shared slot:
//   Direct3D 9Ex: the ring entries are textures shared with that D3D11 device (GPU copy).
//   Direct3D 9:   no sharing at all: GetRenderTargetData into system memory, then UpdateSubresource.
// Frames keep the time of their own Present, so the recording is still one image per Present.
#include "hook_common.h"

#include <d3d9.h>
#include <detours.h>

namespace hk {
namespace {

constexpr int kDevResetSlot = 16, kDevPresentSlot = 17, kDevPresentExSlot = 121, kDevResetExSlot = 132, kScPresentSlot = 3;
constexpr uint32_t kRing = 4;

using DevPresentFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
using DevPresentExFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
using DevResetFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using DevResetExFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DPRESENT_PARAMETERS*, D3DDISPLAYMODEEX*);
using ScPresentFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);

// Detoured functions: up to two distinct implementations of each (plain / Ex, hardware / null devices).
constexpr int kImpls = 2;
DevPresentFn g_present[kImpls] = {};
DevResetFn g_reset[kImpls] = {};
DevPresentExFn g_presentEx[kImpls] = {};
DevResetExFn g_resetEx[kImpls] = {};
ScPresentFn g_scPresent[kImpls] = {};

thread_local int t_present9 = 0;   // inside a hooked Present: a nested one (device -> swap chain) is not counted again

// ---- capture state ------------------------------------------------------------------------------------

struct D9State {
    IDirect3DDevice9* dev = nullptr;   // identity only (the objects below hold the references)
    bool ex = false;
    UINT w = 0, h = 0;
    D3DFORMAT bbFormat = D3DFMT_UNKNOWN, fmt9 = D3DFMT_UNKNOWN;
    D11Set set;   // on our own D3D11 device
    ComPtr<ID3D11Texture2D> bridge11[kRing];       // 9Ex: shared with Direct3D 9
    ComPtr<IDirect3DTexture9> bridge9[kRing];
    ComPtr<IDirect3DSurface9> target[kRing];       // StretchRect destination (9Ex: bridge level 0; 9: render target)
    ComPtr<IDirect3DSurface9> sysmem[kRing];       // 9: GetRenderTargetData destination
    ComPtr<IDirect3DQuery9> query[kRing];
    int64_t qpc[kRing] = {};
    bool busy[kRing] = {};
    uint32_t next = 0;
} g_d9;
std::atomic<bool> g_releasePending{false};

void Destroy9() {
    ReleaseD11Set(g_d9.set);
    g_d9 = D9State{};
    g_releasePending = false;
    SetHolding(Path::D9, false);
}

DXGI_FORMAT DxgiFor(D3DFORMAT f) {
    switch (f) {
    case D3DFMT_A16B16G16R16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case D3DFMT_A2B10G10R10: return DXGI_FORMAT_R10G10B10A2_UNORM;
    default: return DXGI_FORMAT_B8G8R8A8_UNORM;   // D3DFMT_A8R8G8B8
    }
}

bool Setup9(IDirect3DDevice9* dev, const D3DSURFACE_DESC& d, D3DFORMAT fmt9) {
    Destroy9();
    SetHolding(Path::D9, true);
    g_d9.dev = dev;
    g_d9.w = d.Width;
    g_d9.h = d.Height;
    g_d9.bbFormat = d.Format;
    g_d9.fmt9 = fmt9;
    ComPtr<IDirect3DDevice9Ex> devEx;
    g_d9.ex = SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&devEx)));

    D3DDEVICE_CREATION_PARAMETERS cp{};
    dev->GetCreationParameters(&cp);
    ComPtr<IDirect3D9> d3d;
    dev->GetDirect3D(&d3d);
    ComPtr<IDirect3D9Ex> d3dEx;
    LUID luid{};
    const bool haveLuid = d3d && SUCCEEDED(d3d.As(&d3dEx)) && SUCCEEDED(d3dEx->GetAdapterLUID(cp.AdapterOrdinal, &luid));
    D3DADAPTER_IDENTIFIER9 id{};
    if (d3d) d3d->GetAdapterIdentifier(cp.AdapterOrdinal, 0, &id);
    ComPtr<ID3D11Device> dev11 = CreateDeviceOn(haveLuid ? &luid : nullptr, id.VendorId);
    if (!dev11) { SetError(L"Direct3D 9: no Direct3D 11 device on the game's GPU"); return false; }
    const DXGI_FORMAT fmt = DxgiFor(fmt9);
    if (!CreateD11Set(dev11.Get(), d.Width, d.Height, fmt, g_d9.set)) return false;

    for (uint32_t i = 0; i < kRing; ++i) {
        bool ok = SUCCEEDED(dev->CreateQuery(D3DQUERYTYPE_EVENT, &g_d9.query[i]));
        if (ok && g_d9.ex) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = d.Width;
            td.Height = d.Height;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = fmt;
            td.SampleDesc = {1, 0};
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
            ComPtr<IDXGIResource> res;
            HANDLE shared = nullptr;
            ok = SUCCEEDED(dev11->CreateTexture2D(&td, nullptr, &g_d9.bridge11[i])) && SUCCEEDED(g_d9.bridge11[i].As(&res)) &&
                 SUCCEEDED(res->GetSharedHandle(&shared)) &&
                 SUCCEEDED(dev->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, fmt9, D3DPOOL_DEFAULT, &g_d9.bridge9[i], &shared)) &&
                 SUCCEEDED(g_d9.bridge9[i]->GetSurfaceLevel(0, &g_d9.target[i]));
        } else if (ok) {
            ok = SUCCEEDED(dev->CreateRenderTarget(d.Width, d.Height, fmt9, D3DMULTISAMPLE_NONE, 0, FALSE, &g_d9.target[i], nullptr)) &&
                 SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, fmt9, D3DPOOL_SYSTEMMEM, &g_d9.sysmem[i], nullptr));
        }
        if (!ok) {
            SetError(g_d9.ex ? L"Direct3D 9Ex: could not share a texture with Direct3D 11" : L"Direct3D 9: could not create the copy surfaces");
            return false;
        }
    }
    // Direct3D 9 has no HDR10 colour space: 10-bit is SDR, FP16 is scRGB
    SetColorSpace(fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    Publish(g_d9.ex ? gc::kApiD3D9Ex : gc::kApiD3D9, g_d9.set);
    return true;
}

// Ring entry i holds a finished frame: into the next shared slot.
void Deliver(uint32_t i) {
    D11Set& s = g_d9.set;
    const uint32_t slot = NextSlot();
    if (g_d9.ex) {
        s.ctx->CopyResource(s.tex[slot].Get(), g_d9.bridge11[i].Get());
    } else {
        D3DLOCKED_RECT lr{};
        if (FAILED(g_d9.sysmem[i]->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            g_d9.busy[i] = false;
            return;
        }
        s.ctx->UpdateSubresource(s.tex[slot].Get(), 0, nullptr, lr.pBits, static_cast<UINT>(lr.Pitch), 0);
        g_d9.sysmem[i]->UnlockRect();
    }
    s.ctx->Signal(s.fence.Get(), ++s.value);
    s.ctx->Flush();
    g_d9.busy[i] = false;
    FrameDone(slot, s.value, g_d9.qpc[i]);
}

// Delivers finished ring entries, oldest first. `waitOldest`: the ring is full, wait (bounded) for its oldest.
void Drain(bool waitOldest) {
    for (uint32_t k = 0; k < kRing; ++k) {
        const uint32_t i = (g_d9.next + k) % kRing;   // oldest first
        if (!g_d9.busy[i]) continue;
        HRESULT hr = g_d9.query[i]->GetData(nullptr, 0, D3DGETDATA_FLUSH);
        if (hr == S_FALSE && waitOldest && k == 0) {
            const ULONGLONG until = GetTickCount64() + 100;
            while (hr == S_FALSE && GetTickCount64() < until) {
                YieldProcessor();
                hr = g_d9.query[i]->GetData(nullptr, 0, D3DGETDATA_FLUSH);
            }
        }
        if (hr == S_FALSE) return;   // still running: later ones are too
        if (hr == S_OK) Deliver(i);
        else g_d9.busy[i] = false;   // device lost
    }
}

void Capture9(IDirect3DDevice9* dev, IDirect3DSwapChain9* sc) {
    ComPtr<IDirect3DSurface9> bb;
    if (FAILED(sc->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
    D3DSURFACE_DESC d{};
    bb->GetDesc(&d);
    if (d.Width < 2 || d.Height < 2) return;
    if (!g_d9.set || g_d9.dev != dev || g_d9.w != d.Width || g_d9.h != d.Height || g_d9.bbFormat != d.Format) {
        const D3DFORMAT fmt9 = d.Format == D3DFMT_A16B16G16R16F                                 ? D3DFMT_A16B16G16R16F
                               : d.Format == D3DFMT_A2R10G10B10 || d.Format == D3DFMT_A2B10G10R10 ? D3DFMT_A2B10G10R10
                                                                                                  : D3DFMT_A8R8G8B8;
        if (!Setup9(dev, d, fmt9)) { Destroy9(); return; }
    }
    Drain(false);
    const uint32_t i = g_d9.next;
    if (g_d9.busy[i]) Drain(true);
    if (g_d9.busy[i]) return;   // GPU far behind: skip this frame rather than stall the game
    if (FAILED(dev->StretchRect(bb.Get(), nullptr, g_d9.target[i].Get(), nullptr, D3DTEXF_NONE))) {
        if (g_d9.fmt9 != D3DFMT_A8R8G8B8 && d.Format != g_d9.fmt9) {   // no 10-bit conversion: 8-bit then
            if (!Setup9(dev, d, D3DFMT_A8R8G8B8)) Destroy9();
        }
        return;   // also: device lost (the game resets it)
    }
    if (!g_d9.ex && FAILED(dev->GetRenderTargetData(g_d9.target[i].Get(), g_d9.sysmem[i].Get()))) return;
    g_d9.query[i]->Issue(D3DISSUE_END);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    g_d9.qpc[i] = t.QuadPart;
    g_d9.busy[i] = true;
    g_d9.next = (i + 1) % kRing;
}

HWND WindowOf(IDirect3DDevice9* dev, IDirect3DSwapChain9* sc, HWND overrideWnd) {
    if (overrideWnd) return overrideWnd;
    D3DPRESENT_PARAMETERS pp{};
    if (SUCCEEDED(sc->GetPresentParameters(&pp)) && pp.hDeviceWindow) return pp.hDeviceWindow;
    D3DDEVICE_CREATION_PARAMETERS cp{};
    dev->GetCreationParameters(&cp);
    return cp.hFocusWindow;
}

void OnPresent9(IDirect3DDevice9* dev, IDirect3DSwapChain9* scIn, HWND overrideWnd) {
    if (!g_hdr || t_inside) return;
    g_hdr->presents = g_hdr->presents + 1;
    if (Idle() && !g_releasePending) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    t_inside = true;
    ComPtr<IDirect3DSwapChain9> sc = scIn;
    ComPtr<IDirect3DDevice9> scDev;
    if (!sc) dev->GetSwapChain(0, &sc);
    else if (!dev && SUCCEEDED(sc->GetDevice(&scDev))) dev = scDev.Get();
    if (sc && dev) {
        const bool go = Admit(Path::D9, sc.Get(), WindowOf(dev, sc.Get(), overrideWnd));
        if (g_releasePending) Destroy9();
        if (go) Capture9(dev, sc.Get());
    }
    t_inside = false;
}

void BeforeReset(IDirect3DDevice9* dev) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_d9.dev == dev) Destroy9();   // D3DPOOL_DEFAULT objects must be gone, or Reset fails
}

template <int I>
HRESULT STDMETHODCALLTYPE HookDevPresent(IDirect3DDevice9* dev, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    if (t_present9++ == 0) OnPresent9(dev, nullptr, wnd);
    const HRESULT hr = g_present[I](dev, src, dst, wnd, dirty);
    --t_present9;
    return hr;
}

template <int I>
HRESULT STDMETHODCALLTYPE HookDevPresentEx(IDirect3DDevice9Ex* dev, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty, DWORD flags) {
    if (t_present9++ == 0 && !(flags & D3DPRESENT_DONOTWAIT)) OnPresent9(dev, nullptr, wnd);
    const HRESULT hr = g_presentEx[I](dev, src, dst, wnd, dirty, flags);
    --t_present9;
    return hr;
}

template <int I>
HRESULT STDMETHODCALLTYPE HookScPresent(IDirect3DSwapChain9* sc, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty, DWORD flags) {
    if (t_present9++ == 0 && !(flags & D3DPRESENT_DONOTWAIT)) OnPresent9(nullptr, sc, wnd);
    const HRESULT hr = g_scPresent[I](sc, src, dst, wnd, dirty, flags);
    --t_present9;
    return hr;
}

template <int I>
HRESULT STDMETHODCALLTYPE HookDevReset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* pp) {
    BeforeReset(dev);
    return g_reset[I](dev, pp);
}

template <int I>
HRESULT STDMETHODCALLTYPE HookDevResetEx(IDirect3DDevice9Ex* dev, D3DPRESENT_PARAMETERS* pp, D3DDISPLAYMODEEX* mode) {
    BeforeReset(dev);
    return g_resetEx[I](dev, pp, mode);
}

// Detours `target` (once per distinct function) inside the open transaction.
template <class Fn>
void Attach(Fn (&origs)[kImpls], void* target, void* hook0, void* hook1) {
    if (!target) return;
    for (int i = 0; i < kImpls; ++i)
        if (origs[i] && DetourCodeFromPointer(reinterpret_cast<void*>(origs[i]), nullptr) == DetourCodeFromPointer(target, nullptr)) return;
    for (int i = 0; i < kImpls; ++i) {
        if (origs[i]) continue;
        origs[i] = reinterpret_cast<Fn>(target);
        DetourAttach(reinterpret_cast<void**>(&origs[i]), i == 0 ? hook0 : hook1);
        return;
    }
}

void* Slot(void* obj, int slot) { return (*reinterpret_cast<void***>(obj))[slot]; }

void HookDevice(IDirect3DDevice9* dev, bool ex) {
    Attach(g_present, Slot(dev, kDevPresentSlot), reinterpret_cast<void*>(&HookDevPresent<0>), reinterpret_cast<void*>(&HookDevPresent<1>));
    Attach(g_reset, Slot(dev, kDevResetSlot), reinterpret_cast<void*>(&HookDevReset<0>), reinterpret_cast<void*>(&HookDevReset<1>));
    if (ex) {
        Attach(g_presentEx, Slot(dev, kDevPresentExSlot), reinterpret_cast<void*>(&HookDevPresentEx<0>), reinterpret_cast<void*>(&HookDevPresentEx<1>));
        Attach(g_resetEx, Slot(dev, kDevResetExSlot), reinterpret_cast<void*>(&HookDevResetEx<0>), reinterpret_cast<void*>(&HookDevResetEx<1>));
    }
    ComPtr<IDirect3DSwapChain9> sc;
    if (SUCCEEDED(dev->GetSwapChain(0, &sc)) && sc)
        Attach(g_scPresent, Slot(sc.Get(), kScPresentSlot), reinterpret_cast<void*>(&HookScPresent<0>), reinterpret_cast<void*>(&HookScPresent<1>));
}

LRESULT CALLBACK DummyProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

} // namespace

void ReleaseD9() {
    if (g_d9.set || g_d9.dev) g_releasePending = true;
}

// Only when the game already has d3d9.dll loaded (never loads it into another game).
bool InstallD3D9Hooks() {
    HMODULE d3d9 = GetModuleHandleW(L"d3d9.dll");
    if (!d3d9) return false;
    using CreateFn = IDirect3D9*(WINAPI*)(UINT);
    using CreateExFn = HRESULT(WINAPI*)(UINT, IDirect3D9Ex**);
    auto create = reinterpret_cast<CreateFn>(GetProcAddress(d3d9, "Direct3DCreate9"));
    auto createEx = reinterpret_cast<CreateExFn>(GetProcAddress(d3d9, "Direct3DCreate9Ex"));

    WNDCLASSW wc{};
    wc.lpfnWndProc = DummyProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"OpenRecHookDummy9";
    RegisterClassW(&wc);
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    if (!wnd) return false;
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_UNKNOWN;
    pp.BackBufferWidth = pp.BackBufferHeight = 2;
    pp.hDeviceWindow = wnd;
    const DWORD flags = D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_NOWINDOWCHANGES | D3DCREATE_FPU_PRESERVE;
    bool ok = false;
    t_inside = true;   // our dummy devices' calls are not the game's
    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    // every kind of device the game may have: Ex and plain, hardware and null (their vtables can differ)
    for (D3DDEVTYPE type : {D3DDEVTYPE_HAL, D3DDEVTYPE_NULLREF}) {
        if (createEx) {
            ComPtr<IDirect3D9Ex> d3dEx;
            ComPtr<IDirect3DDevice9Ex> dev;
            D3DPRESENT_PARAMETERS p = pp;
            if (SUCCEEDED(createEx(D3D_SDK_VERSION, &d3dEx)) && SUCCEEDED(d3dEx->CreateDeviceEx(D3DADAPTER_DEFAULT, type, wnd, flags, &p, nullptr, &dev))) {
                HookDevice(dev.Get(), true);
                ok = true;
            }
        }
        if (create) {
            ComPtr<IDirect3D9> d3d;
            d3d.Attach(create(D3D_SDK_VERSION));
            ComPtr<IDirect3DDevice9> dev;
            D3DPRESENT_PARAMETERS p = pp;
            if (d3d && SUCCEEDED(d3d->CreateDevice(D3DADAPTER_DEFAULT, type, wnd, flags, &p, &dev))) {
                HookDevice(dev.Get(), false);
                ok = true;
            }
        }
    }
    // the dummy devices are released before the detours go live (their Release runs the original code)
    ok = DetourTransactionCommit() == NO_ERROR && ok;
    t_inside = false;
    DestroyWindow(wnd);
    return ok;
}

} // namespace hk
