// Shared state of OpenREC's game-capture hook (openrec-hook64.dll / openrec-hook32.dll).
//
// Three capture paths feed the same shared memory (game_capture_shared.h):
//   hook_dxgi.cpp  IDXGISwapChain::Present (D3D11 / D3D12), vtable patch after injection
//   hook_gl.cpp    SwapBuffers / wglSwapBuffers (import table patch) + WGL_NV_DX_interop2
//   hook_vk.cpp    vkQueuePresentKHR as an implicit Vulkan layer (loaded when the game starts)
//   hook_d3d9.cpp  IDirect3DDevice9(Ex)::Present / PresentEx, IDirect3DSwapChain9::Present (vtable patch)
// Only one path captures at a time (the first to present the target window; another takes over after
// one quiet second). The DLL never unloads (a game thread may be inside it at any moment), but between
// recordings it is inert: a watcher thread takes the DXGI and OpenGL hooks out (the game's own functions
// are called directly again) once every capture resource is released, and puts them back when OpenREC
// starts another recording. Nothing of the game is held meanwhile. GPU resources whose last copy is still
// in flight are released later by that thread, never waited for on a game thread.
#pragma once

#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>

#include "game_capture_shared.h"

namespace hk {

using Microsoft::WRL::ComPtr;

extern gc::Header* volatile g_hdr;   // null until OpenREC's shared memory is open
extern std::mutex g_mutex;           // capture state (all paths)
extern thread_local bool t_inside;   // inside our own work: nested Present / submit calls pass through

enum class Path { Dxgi, Gl, Vk, D9 };

// Textures shared with OpenREC (NT handles) and a shared fence, on a D3D11 device: the game's own (D3D11)
// or one the hook opens on the game's GPU (OpenGL, Vulkan).
struct D11Set {
    ComPtr<ID3D11Device5> dev;
    ComPtr<ID3D11DeviceContext4> ctx;
    ComPtr<ID3D11Fence> fence;
    ComPtr<ID3D11Texture2D> tex[gc::kSlots];
    HANDLE fenceHandle = nullptr, texHandle[gc::kSlots] = {};
    UINT w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    uint64_t value = 0;
    explicit operator bool() const { return dev != nullptr; }
};
bool CreateD11Set(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt, D11Set& s);
void ReleaseD11Set(D11Set& s);
// The handles of a released generation stay open until the next one is released, so OpenREC never
// duplicates a handle value that was closed and reused meanwhile.
void RetireHandles(HANDLE fence, const HANDLE* tex);
LUID DeviceLuid(ID3D11Device* dev);
// Publishes a new generation of textures to OpenREC.
void Publish(uint32_t api, UINT w, UINT h, DXGI_FORMAT fmt, LUID luid, HANDLE fence, const HANDLE* tex);
void Publish(uint32_t api, const D11Set& s);
// The slot after the newest published one.
uint32_t NextSlot();
// `slot` now holds a frame, complete once the shared fence reaches `value`.
void FrameDone(uint32_t slot, uint64_t value, int64_t presentQpc = 0);
void SetError(const wchar_t* msg);
void SetColorSpace(uint32_t cs);
DXGI_FORMAT ShareableFormat(DXGI_FORMAT f);
// A D3D11 device on the adapter with this LUID, else the first with this PCI vendor id, else the default.
ComPtr<ID3D11Device> CreateDeviceOn(const LUID* luid, UINT vendorId);
// Patches one vtable entry (the original is stored first: a game thread may call it at once).
bool PatchSlot(void** vt, int slot, void* fn, void** orig);
// Puts `orig` back in a vtable entry, only if it still holds `fn` (another hook chained after ours stays).
bool RestoreSlot(void** vt, int slot, void* fn, void* orig);

// Called by every path at each present, with g_mutex held: false = do not capture this one. Handles
// OpenREC stopping / going away, a new recording, the target window and which path owns the capture.
bool Admit(Path path, void* id, HWND window);
// Lock-free check for the common idle case (nothing requested, nothing held).
bool Idle();
void SetHolding(Path path, bool holding);

// Vulkan layer: starts the hook once OpenREC's shared memory appears (polled twice a second).
void PollStart();

// per path
bool InstallDxgiHooks();
bool InstallGlHooks();
bool InstallD3D9Hooks();
void ReleaseDxgi();
void ReleaseGl();   // only marks: GL objects are deleted on the thread that owns the context
void ReleaseVk();
// Hooks in or out (watcher thread). OpenGL: out only once its resources are gone (released on the game's
// render thread at a swap).
void SetDxgiHooks(bool on);
void SetGlHooks(bool on);
bool GlReleasePending();
// D3D12 capture sets whose last copy was still on the GPU when released (watcher thread).
void ServiceDxgiLeftovers();
void ReleaseD9();   // only marks: Direct3D 9 objects are released on the game's render thread

} // namespace hk
