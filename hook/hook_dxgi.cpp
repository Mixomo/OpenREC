// DXGI path: IDXGISwapChain::Present / Present1 (and SetColorSpace1, to know HDR10 from SDR) are
// patched in the swap chain vtable found on a dummy swap chain. Every Present of the game's swap chain
// first copies the back buffer into a shared texture. The swap chain itself is never touched, so it
// keeps its presentation mode (Independent Flip, VRR); only a GPU copy per frame is added.
//   D3D11: CopyResource on the game's immediate context, then Signal on a shared ID3D11Fence.
//   D3D12: a copy command list on the swap chain's queue, then Signal on a shared ID3D12Fence.
//   D3D10: no fences there: a ring of textures shared with a D3D11 device of the hook, synchronised by
//          event queries (see Copy10).
#include "hook_common.h"

#include <d3d10_1.h>
#include <d3d12.h>

#include <vector>

namespace hk {
namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using SetColorSpace1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, DXGI_COLOR_SPACE_TYPE);
using ExecuteCommandListsFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

constexpr int kPresentSlot = 8, kPresent1Slot = 22, kSetColorSpace1Slot = 38, kExecuteCommandListsSlot = 10;

// Originals per patched vtable (D3D11 and D3D12 swap chains may use different ones).
struct VtHooks {
    void** vt = nullptr;
    PresentFn present = nullptr;
    Present1Fn present1 = nullptr;
    SetColorSpace1Fn setColorSpace1 = nullptr;
    unsigned out = 0;   // bit 0 Present, 1 Present1, 2 SetColorSpace1: taken out, may be put back in
};
VtHooks g_vts[4];
std::atomic<int> g_vtCount{0};
ExecuteCommandListsFn g_executeCommandLists = nullptr;
bool g_eclOut = false;
void** g_queueVt = nullptr;   // D3D12 command queue vtable (ExecuteCommandLists patched there)
// The last direct queue that executed work (while hooked): a reference is held, dropped when the hooks go
// out, so a queue the game releases is never used and never kept alive past the recording.
std::mutex g_queueMutex;
ComPtr<ID3D12CommandQueue> g_lastQueue;
std::atomic<ID3D12CommandQueue*> g_lastQueueRaw{nullptr};

// colour space per swap chain (set before the hook was in place: unknown)
struct ColorSpaceEntry { void* sc; UINT cs; };
ColorSpaceEntry g_colorSpaces[8];

const VtHooks& HooksFor(void* obj) {
    void** vt = *reinterpret_cast<void***>(obj);
    const int n = g_vtCount.load();
    for (int i = 0; i < n; ++i)
        if (g_vts[i].vt == vt) return g_vts[i];
    return g_vts[0];
}

// ---- capture state --------------------------------------------------------------------------------

D11Set g_d11;   // D3D11 games: on the game's device
struct D3D12State {
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    HANDLE fenceHandle = nullptr, texHandle[gc::kSlots] = {};
    HANDLE fenceEvent = nullptr;
    uint64_t value = 0;
    UINT w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    struct Slot {
        ComPtr<ID3D12Resource> res;
        ComPtr<ID3D12CommandAllocator> alloc;
        ComPtr<ID3D12GraphicsCommandList> list;
        uint64_t used = 0;
    } slot[gc::kSlots];
} g_d12;

// Direct3D 10 runs on Direct3D 11, but its device can neither signal fences nor create keyed-mutex
// textures: the game's device copies each back buffer into a ring of textures shared (legacy handles) with
// a D3D11 device of ours on the same GPU and ends an event query; once the query completes (seen at a
// later Present: the game never waits), our device copies that entry into the shared slot and signals.
constexpr uint32_t kRing10 = 4;
struct D3D10State {
    ComPtr<ID3D10Device> game;
    ComPtr<ID3D10Texture2D> bridgeGame[kRing10];
    ComPtr<ID3D11Texture2D> bridgeOurs[kRing10];
    ComPtr<ID3D10Query> query[kRing10];
    int64_t qpc[kRing10] = {};
    bool busy[kRing10] = {};
    uint32_t next = 0;
    D11Set set;   // on our device
} g_d10;

bool Create10(ID3D10Device* game, UINT w, UINT h, DXGI_FORMAT fmt) {
    ReleaseDxgi();
    SetHolding(Path::Dxgi, true);
    g_d10.game = game;
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> ad;
    DXGI_ADAPTER_DESC adesc{};
    if (SUCCEEDED(game->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&ad))) ad->GetDesc(&adesc);
    const LUID luid = adesc.AdapterLuid;
    ComPtr<ID3D11Device> ours = CreateDeviceOn(&luid, 0);
    if (!ours || !CreateD11Set(ours.Get(), w, h, fmt, g_d10.set)) {
        SetError(L"Direct3D 10: no Direct3D 11 device on the game's GPU");
        return false;
    }
    D3D10_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc = {1, 0};
    td.Usage = D3D10_USAGE_DEFAULT;
    td.BindFlags = D3D10_BIND_SHADER_RESOURCE | D3D10_BIND_RENDER_TARGET;
    td.MiscFlags = D3D10_RESOURCE_MISC_SHARED;
    const D3D10_QUERY_DESC qd{D3D10_QUERY_EVENT, 0};
    HRESULT hr = S_OK;
    for (uint32_t i = 0; SUCCEEDED(hr) && i < kRing10; ++i) {
        ComPtr<IDXGIResource> res;
        HANDLE shared = nullptr;
        hr = game->CreateTexture2D(&td, nullptr, &g_d10.bridgeGame[i]);
        if (SUCCEEDED(hr)) hr = g_d10.bridgeGame[i].As(&res);
        if (SUCCEEDED(hr)) hr = res->GetSharedHandle(&shared);
        if (SUCCEEDED(hr)) hr = ours->OpenSharedResource(shared, IID_PPV_ARGS(&g_d10.bridgeOurs[i]));
        if (SUCCEEDED(hr)) hr = game->CreateQuery(&qd, &g_d10.query[i]);
    }
    if (FAILED(hr)) {
        wchar_t msg[160];
        swprintf_s(msg, L"Direct3D 10: could not share a texture with Direct3D 11 (0x%08lX)", static_cast<unsigned long>(hr));
        SetError(msg);
        return false;
    }
    Publish(gc::kApiD3D10, g_d10.set);
    return true;
}

// Finished ring entries into the shared slots, oldest first; `waitOldest`: the ring is full.
void Drain10(bool waitOldest) {
    for (uint32_t k = 0; k < kRing10; ++k) {
        const uint32_t i = (g_d10.next + k) % kRing10;
        if (!g_d10.busy[i]) continue;
        HRESULT hr = g_d10.query[i]->GetData(nullptr, 0, 0);
        if (hr == S_FALSE && waitOldest && k == 0) {
            const ULONGLONG until = GetTickCount64() + 100;
            while (hr == S_FALSE && GetTickCount64() < until) {
                YieldProcessor();
                hr = g_d10.query[i]->GetData(nullptr, 0, 0);
            }
        }
        if (hr == S_FALSE) return;
        g_d10.busy[i] = false;
        if (hr != S_OK) continue;
        D11Set& s = g_d10.set;
        const uint32_t slot = NextSlot();
        s.ctx->CopyResource(s.tex[slot].Get(), g_d10.bridgeOurs[i].Get());
        s.ctx->Signal(s.fence.Get(), ++s.value);
        s.ctx->Flush();
        FrameDone(slot, s.value, g_d10.qpc[i]);
    }
}

void Copy10(IDXGISwapChain* sc, ID3D10Device* game) {
    ComPtr<ID3D10Texture2D> bb;
    if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&bb)))) return;
    D3D10_TEXTURE2D_DESC d{};
    bb->GetDesc(&d);
    const DXGI_FORMAT fmt = ShareableFormat(d.Format);
    if (fmt == DXGI_FORMAT_UNKNOWN) { SetError(L"Unsupported back buffer format"); return; }
    D11Set& s = g_d10.set;
    if (!s || g_d10.game.Get() != game || s.w != d.Width || s.h != d.Height || s.fmt != fmt)
        if (!Create10(game, d.Width, d.Height, fmt)) { ReleaseDxgi(); return; }
    Drain10(false);
    const uint32_t i = g_d10.next;
    if (g_d10.busy[i]) Drain10(true);
    if (g_d10.busy[i]) return;   // GPU far behind: skip rather than stall the game
    if (d.SampleDesc.Count > 1) game->ResolveSubresource(g_d10.bridgeGame[i].Get(), 0, bb.Get(), 0, fmt);
    else game->CopyResource(g_d10.bridgeGame[i].Get(), bb.Get());
    g_d10.query[i]->End();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    g_d10.qpc[i] = t.QuadPart;
    g_d10.busy[i] = true;
    g_d10.next = (i + 1) % kRing10;
}

// A released D3D12 set whose last copy was still queued on the GPU: kept until the fence passes it (the
// watcher thread checks; the game's thread never waits).
struct Leftover12 {
    D3D12State set;
    ULONGLONG since = 0;
};
std::mutex g_leftoverMutex;
std::vector<Leftover12> g_leftovers;

void Release12() {
    // Our copies may still be queued on the game's queue: the textures, command allocators and lists they
    // use must outlive them. Not waited for here (this is the game's Present): the set goes to the
    // leftovers and is released once the GPU is past it.
    if (g_d12.fenceHandle || g_d12.texHandle[0]) RetireHandles(g_d12.fenceHandle, g_d12.texHandle);
    g_d12.fenceHandle = nullptr;
    for (auto& h : g_d12.texHandle) h = nullptr;
    HANDLE ev = g_d12.fenceEvent;
    g_d12.fenceEvent = nullptr;
    if (g_d12.fence && g_d12.value && g_d12.fence->GetCompletedValue() < g_d12.value &&
        !(g_d12.dev && g_d12.dev->GetDeviceRemovedReason() != S_OK)) {   // a removed device runs nothing more
        std::lock_guard<std::mutex> lock(g_leftoverMutex);
        g_leftovers.push_back({std::move(g_d12), GetTickCount64()});
    }
    g_d12 = D3D12State{};
    g_d12.fenceEvent = ev;
}

bool Create11(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt, uint32_t api) {
    ReleaseDxgi();
    if (!CreateD11Set(dev, w, h, fmt, g_d11)) return false;
    SetHolding(Path::Dxgi, true);
    Publish(api, g_d11);
    return true;
}

bool Create12(ID3D12Device* dev, ID3D12CommandQueue* queue, UINT w, UINT h, DXGI_FORMAT fmt) {
    ReleaseDxgi();
    SetHolding(Path::Dxgi, true);
    g_d12.dev = dev;
    g_d12.queue = queue;
    if (!g_d12.fenceEvent) g_d12.fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&g_d12.fence))) ||
        FAILED(dev->CreateSharedHandle(g_d12.fence.Get(), nullptr, GENERIC_ALL, nullptr, &g_d12.fenceHandle))) {
        SetError(L"Could not create the shared D3D12 fence");
        return false;
    }
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = fmt;
    rd.SampleDesc = {1, 0};
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    // simultaneous access: COMMON promotes to COPY_DEST by itself, and OpenREC's device reads it
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    for (uint32_t i = 0; i < gc::kSlots; ++i) {
        auto& s = g_d12.slot[i];
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&s.res))) ||
            FAILED(dev->CreateSharedHandle(s.res.Get(), nullptr, GENERIC_ALL, nullptr, &g_d12.texHandle[i])) ||
            FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.alloc))) ||
            FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.alloc.Get(), nullptr, IID_PPV_ARGS(&s.list)))) {
            SetError(L"Could not create the shared D3D12 textures");
            return false;
        }
        s.list->Close();
    }
    g_d12.w = w;
    g_d12.h = h;
    g_d12.fmt = fmt;
    Publish(gc::kApiD3D12, w, h, fmt, dev->GetAdapterLuid(), g_d12.fenceHandle, g_d12.texHandle);
    return true;
}

void Copy11(IDXGISwapChain* sc, ID3D11Device* dev) {
    ComPtr<ID3D11Texture2D> bb;
    if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&bb)))) return;
    D3D11_TEXTURE2D_DESC d{};
    bb->GetDesc(&d);
    const DXGI_FORMAT fmt = ShareableFormat(d.Format);
    if (fmt == DXGI_FORMAT_UNKNOWN) { SetError(L"Unsupported back buffer format"); return; }
    ComPtr<ID3D11Device5> dev5;
    dev->QueryInterface(IID_PPV_ARGS(&dev5));
    if (!g_d11 || g_d11.dev != dev5 || g_d11.w != d.Width || g_d11.h != d.Height || g_d11.fmt != fmt)
        if (!Create11(dev, d.Width, d.Height, fmt, gc::kApiD3D11)) { ReleaseDxgi(); return; }
    const uint32_t slot = NextSlot();
    if (d.SampleDesc.Count > 1) g_d11.ctx->ResolveSubresource(g_d11.tex[slot].Get(), 0, bb.Get(), 0, fmt);
    else g_d11.ctx->CopyResource(g_d11.tex[slot].Get(), bb.Get());
    g_d11.ctx->Signal(g_d11.fence.Get(), ++g_d11.value);   // the Present that follows flushes it
    FrameDone(slot, g_d11.value);
}

void Copy12(IDXGISwapChain* sc, ID3D12CommandQueue* queue) {
    ComPtr<IDXGISwapChain3> sc3;
    ComPtr<ID3D12Resource> bb;
    if (FAILED(sc->QueryInterface(IID_PPV_ARGS(&sc3))) || FAILED(sc3->GetBuffer(sc3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&bb))))
        return;
    const D3D12_RESOURCE_DESC d = bb->GetDesc();
    const DXGI_FORMAT fmt = ShareableFormat(d.Format);
    if (fmt == DXGI_FORMAT_UNKNOWN || d.SampleDesc.Count > 1) { SetError(L"Unsupported back buffer format"); return; }
    ComPtr<ID3D12Device> dev;
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&dev)))) return;
    if (!g_d12.fence || g_d12.queue.Get() != queue || g_d12.w != d.Width || g_d12.h != d.Height || g_d12.fmt != fmt)
        if (!Create12(dev.Get(), queue, static_cast<UINT>(d.Width), d.Height, fmt)) { ReleaseDxgi(); return; }
    const uint32_t slot = NextSlot();
    auto& s = g_d12.slot[slot];
    if (g_d12.fence->GetCompletedValue() < s.used) return;   // GPU still busy with this slot: skip the frame
    if (FAILED(s.alloc->Reset()) || FAILED(s.list->Reset(s.alloc.Get(), nullptr))) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = bb.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    s.list->ResourceBarrier(1, &b);
    s.list->CopyResource(s.res.Get(), bb.Get());
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    s.list->ResourceBarrier(1, &b);
    if (FAILED(s.list->Close())) return;
    ID3D12CommandList* lists[] = {s.list.Get()};
    queue->ExecuteCommandLists(1, lists);   // t_inside is set: our own hook passes it through
    queue->Signal(g_d12.fence.Get(), ++g_d12.value);
    s.used = g_d12.value;
    FrameDone(slot, g_d12.value);
}

HWND SwapChainWindow(IDXGISwapChain* sc) {
    HWND hwnd = nullptr;
    ComPtr<IDXGISwapChain1> sc1;
    if (SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc1)))) sc1->GetHwnd(&hwnd);
    if (!hwnd) {
        DXGI_SWAP_CHAIN_DESC d{};
        if (SUCCEEDED(sc->GetDesc(&d))) hwnd = d.OutputWindow;
    }
    return hwnd;
}

// D3D12 swap chain: its queue, or (when it does not hand it out) the last direct queue that executed work
// on the same device.
ComPtr<ID3D12CommandQueue> QueueOf(IDXGISwapChain* sc) {
    ComPtr<ID3D12CommandQueue> queue;
    if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&queue))) && queue) return queue;
    queue.Reset();
    ComPtr<ID3D12Device> dev12, qdev;
    ComPtr<ID3D12CommandQueue> q;
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        q = g_lastQueue;
    }
    if (q && SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&dev12))) && SUCCEEDED(q->GetDevice(IID_PPV_ARGS(&qdev))) && qdev == dev12) queue = q;
    return queue;
}

void Capture(IDXGISwapChain* sc, HWND window) {
    std::lock_guard<std::mutex> lock(g_mutex);
    t_inside = true;
    if (Admit(Path::Dxgi, sc, window)) {
        for (auto& e : g_colorSpaces)
            if (e.sc == sc) SetColorSpace(e.cs);
        ComPtr<ID3D11Device> dev11;
        ComPtr<ID3D10Device> dev10;
        // D3D10 before D3D11: a D3D10 device also answers to ID3D11Device (not the other way round)
        if (ComPtr<ID3D12CommandQueue> queue = QueueOf(sc)) Copy12(sc, queue.Get());
        else if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&dev10))) && dev10) Copy10(sc, dev10.Get());
        else if (SUCCEEDED(sc->GetDevice(IID_PPV_ARGS(&dev11))) && dev11) Copy11(sc, dev11.Get());
    }
    t_inside = false;
}

void OnPresent(IDXGISwapChain* sc) {
    if (!g_hdr || t_inside) return;
    g_hdr->presents = g_hdr->presents + 1;
    if (!Idle()) Capture(sc, SwapChainWindow(sc));
}

HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    const VtHooks& h = HooksFor(sc);
    if (!(flags & DXGI_PRESENT_TEST)) OnPresent(sc);
    return h.present(sc, sync, flags);
}

HRESULT STDMETHODCALLTYPE HookPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    const VtHooks& h = HooksFor(sc);
    if (!(flags & DXGI_PRESENT_TEST)) OnPresent(sc);
    return h.present1(sc, sync, flags, params);
}

HRESULT STDMETHODCALLTYPE HookSetColorSpace1(IDXGISwapChain3* sc, DXGI_COLOR_SPACE_TYPE cs) {
    const VtHooks& h = HooksFor(sc);
    const HRESULT hr = h.setColorSpace1(sc, cs);
    if (SUCCEEDED(hr)) {
        std::lock_guard<std::mutex> lock(g_mutex);
        ColorSpaceEntry* slot = nullptr;
        for (auto& e : g_colorSpaces)
            if (e.sc == sc) slot = &e;
        for (auto& e : g_colorSpaces)
            if (!slot && !e.sc) slot = &e;
        if (!slot) slot = &g_colorSpaces[0];
        slot->sc = sc;
        slot->cs = cs;
    }
    return hr;
}

void STDMETHODCALLTYPE HookExecuteCommandLists(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists) {
    if (!t_inside && q != g_lastQueueRaw.load(std::memory_order_relaxed) && q->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        g_lastQueue = q;   // one reference, to the newest only
        g_lastQueueRaw.store(q);
    }
    g_executeCommandLists(q, n, lists);
}

void HookSwapChainVtable(IDXGISwapChain1* sc) {
    void** vt = *reinterpret_cast<void***>(sc);
    const int n = g_vtCount.load();
    for (int i = 0; i < n; ++i)
        if (g_vts[i].vt == vt) return;
    if (n >= 4) return;
    VtHooks& h = g_vts[n];
    h.vt = vt;
    ComPtr<IDXGISwapChain3> sc3;
    const bool has3 = SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc3))) && static_cast<void*>(sc3.Get()) == static_cast<void*>(sc);
    // originals first, then the entry is published, then the slots are swapped
    h.present = reinterpret_cast<PresentFn>(vt[kPresentSlot]);
    h.present1 = reinterpret_cast<Present1Fn>(vt[kPresent1Slot]);
    if (has3) h.setColorSpace1 = reinterpret_cast<SetColorSpace1Fn>(vt[kSetColorSpace1Slot]);
    g_vtCount.store(n + 1);
    void* orig = nullptr;
    PatchSlot(vt, kPresentSlot, reinterpret_cast<void*>(&HookPresent), &orig);
    PatchSlot(vt, kPresent1Slot, reinterpret_cast<void*>(&HookPresent1), &orig);
    if (has3) PatchSlot(vt, kSetColorSpace1Slot, reinterpret_cast<void*>(&HookSetColorSpace1), &orig);
}

LRESULT CALLBACK DummyProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

} // namespace

// Only a slot we really took out goes back in. When another hook had chained in on top of ours (its saved
// "original" is our function), restoring is refused and we stay in place: taking that hook's entry as our
// original on the way back in would make the two call each other forever inside the game's Present.
void SetDxgiHooks(bool on) {
    auto in = [](void** vt, int slot, void* fn, void** orig, bool& out) {
        if (!out) return;
        out = false;
        if (vt[slot] == fn) return;
        *orig = vt[slot];   // the original, or a hook that chained in while we were out (it calls the original)
        void* unused = nullptr;
        PatchSlot(vt, slot, fn, &unused);
    };
    const int n = g_vtCount.load();
    for (int i = 0; i < n; ++i) {
        VtHooks& h = g_vts[i];
        const int slots[] = {kPresentSlot, kPresent1Slot, kSetColorSpace1Slot};
        void* const fns[] = {reinterpret_cast<void*>(&HookPresent), reinterpret_cast<void*>(&HookPresent1),
                             reinterpret_cast<void*>(&HookSetColorSpace1)};
        void** const origs[] = {reinterpret_cast<void**>(&h.present), reinterpret_cast<void**>(&h.present1),
                                reinterpret_cast<void**>(&h.setColorSpace1)};
        for (int k = 0; k < 3; ++k) {
            if (!*origs[k]) continue;
            const unsigned m = 1u << k;
            if (on) {
                bool out = (h.out & m) != 0;
                in(h.vt, slots[k], fns[k], origs[k], out);
                h.out &= ~m;
            } else if (!(h.out & m) && RestoreSlot(h.vt, slots[k], fns[k], *origs[k])) {
                h.out |= m;
            }
        }
    }
    if (g_queueVt && g_executeCommandLists) {
        if (on) in(g_queueVt, kExecuteCommandListsSlot, reinterpret_cast<void*>(&HookExecuteCommandLists), reinterpret_cast<void**>(&g_executeCommandLists), g_eclOut);
        else if (!g_eclOut)
            g_eclOut = RestoreSlot(g_queueVt, kExecuteCommandListsSlot, reinterpret_cast<void*>(&HookExecuteCommandLists), reinterpret_cast<void*>(g_executeCommandLists));
    }
    if (!on) {   // nothing of the game kept while hooks are out
        std::lock_guard<std::mutex> lock(g_queueMutex);
        g_lastQueue.Reset();
        g_lastQueueRaw.store(nullptr);
    }
}

void ServiceDxgiLeftovers() {
    std::lock_guard<std::mutex> lock(g_leftoverMutex);
    for (auto it = g_leftovers.begin(); it != g_leftovers.end();) {
        D3D12State& s = it->set;
        const bool done = !s.fence || s.fence->GetCompletedValue() >= s.value || (s.dev && s.dev->GetDeviceRemovedReason() != S_OK);
        if (done) {
            it = g_leftovers.erase(it);
        } else if (GetTickCount64() - it->since > 60'000) {
            // the GPU never got there (hung): leak rather than free memory it may still touch
            for (auto& sl : s.slot) {
                sl.res.Detach();
                sl.alloc.Detach();
                sl.list.Detach();
            }
            s.fence.Detach();
            s.queue.Detach();
            s.dev.Detach();
            it = g_leftovers.erase(it);
        } else {
            ++it;
        }
    }
}

void ReleaseDxgi() {
    ReleaseD11Set(g_d11);
    ReleaseD11Set(g_d10.set);
    g_d10 = D3D10State{};
    Release12();
    SetHolding(Path::Dxgi, false);
}

bool InstallDxgiHooks() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DummyProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"OpenRecHookDummy";
    RegisterClassW(&wc);
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    if (!wnd) return false;

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = 64;
    sd.Height = 64;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc = {1, 0};
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    ComPtr<IDXGIFactory2> factory;
    bool ok = false;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        ComPtr<ID3D11Device> dev;
        if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr))) {
            ComPtr<IDXGISwapChain1> sc;
            if (SUCCEEDED(factory->CreateSwapChainForHwnd(dev.Get(), wnd, &sd, nullptr, nullptr, &sc))) {
                HookSwapChainVtable(sc.Get());
                ok = true;
            }
        }
        // D3D12 only when the game uses it (never load d3d12.dll into another game)
        if (HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll")) {
            auto create = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(d3d12, "D3D12CreateDevice"));
            ComPtr<ID3D12Device> dev12;
            if (create && SUCCEEDED(create(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev12)))) {
                D3D12_COMMAND_QUEUE_DESC qd{};
                qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
                ComPtr<ID3D12CommandQueue> queue;
                if (SUCCEEDED(dev12->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) {
                    ComPtr<IDXGISwapChain1> sc;
                    if (SUCCEEDED(factory->CreateSwapChainForHwnd(queue.Get(), wnd, &sd, nullptr, nullptr, &sc))) {
                        HookSwapChainVtable(sc.Get());
                        ok = true;
                    }
                    // the original is stored before the slot is swapped (a game thread may call it at once)
                    g_queueVt = *reinterpret_cast<void***>(queue.Get());
                    PatchSlot(g_queueVt, kExecuteCommandListsSlot, reinterpret_cast<void*>(&HookExecuteCommandLists),
                              reinterpret_cast<void**>(&g_executeCommandLists));
                }
            }
        }
    }
    DestroyWindow(wnd);
    return ok;
}

} // namespace hk
