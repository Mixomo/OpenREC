// OpenGL path: SwapBuffers (gdi32) and wglSwapBuffers (opengl32) are patched in the import tables of
// the game's modules. Before each swap the back buffer is blitted (flipped to top-down) into a D3D11
// texture shared with OpenREC, through WGL_NV_DX_interop2 (NVIDIA, AMD and Intel drivers have it).
// The GL objects live on the game's context and are only touched on the thread that swaps.
#include "hook_common.h"

#include <tlhelp32.h>

#include <cstring>

namespace hk {
namespace {

// ---- GL / WGL declarations (opengl32 is never linked: it is only used when the game loaded it) ---------

using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLbitfield = unsigned int;
using GLboolean = unsigned char;
using GLubyte = unsigned char;

constexpr GLenum GL_TEXTURE_2D = 0x0DE1, GL_SCISSOR_TEST = 0x0C11, GL_READ_BUFFER = 0x0C02, GL_BACK = 0x0405,
                 GL_VENDOR = 0x1F00, GL_NEAREST = 0x2600, GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9,
                 GL_READ_FRAMEBUFFER_BINDING = 0x8CAA, GL_DRAW_FRAMEBUFFER_BINDING = 0x8CA6, GL_COLOR_ATTACHMENT0 = 0x8CE0,
                 GL_FRAMEBUFFER_SRGB = 0x8DB9, GL_FRAMEBUFFER_COMPLETE = 0x8CD5, GL_NO_ERROR = 0, GL_RENDERBUFFER = 0x8D41,
                 GL_RENDERBUFFER_BINDING = 0x8CA7, GL_SAMPLES = 0x80A9, GL_RGBA8 = 0x8058, GL_RGB10_A2 = 0x8059, GL_RGBA16F = 0x881A;
constexpr int WGL_PIXEL_TYPE_ARB = 0x2013, WGL_TYPE_RGBA_FLOAT_ARB = 0x21A0, WGL_RED_BITS_ARB = 0x2015, WGL_SAMPLES_ARB = 0x2042;
constexpr GLbitfield GL_COLOR_BUFFER_BIT = 0x4000;
constexpr GLenum WGL_ACCESS_WRITE_DISCARD_NV = 0x0002;

struct Gl {
    // opengl32 exports
    HGLRC(WINAPI* wglGetCurrentContext)() = nullptr;
    HDC(WINAPI* wglGetCurrentDC)() = nullptr;
    PROC(WINAPI* wglGetProcAddress)(LPCSTR) = nullptr;
    void(WINAPI* glGetIntegerv)(GLenum, GLint*) = nullptr;
    GLboolean(WINAPI* glIsEnabled)(GLenum) = nullptr;
    void(WINAPI* glEnable)(GLenum) = nullptr;
    void(WINAPI* glDisable)(GLenum) = nullptr;
    void(WINAPI* glReadBuffer)(GLenum) = nullptr;
    void(WINAPI* glGenTextures)(GLsizei, GLuint*) = nullptr;
    void(WINAPI* glDeleteTextures)(GLsizei, const GLuint*) = nullptr;
    const GLubyte*(WINAPI* glGetString)(GLenum) = nullptr;
    GLenum(WINAPI* glGetError)() = nullptr;
    // extensions (wglGetProcAddress)
    const char*(WINAPI* wglGetExtensionsStringARB)(HDC) = nullptr;
    HANDLE(WINAPI* wglDXOpenDeviceNV)(void*) = nullptr;
    BOOL(WINAPI* wglDXCloseDeviceNV)(HANDLE) = nullptr;
    HANDLE(WINAPI* wglDXRegisterObjectNV)(HANDLE, void*, GLuint, GLenum, GLenum) = nullptr;
    BOOL(WINAPI* wglDXUnregisterObjectNV)(HANDLE, HANDLE) = nullptr;
    BOOL(WINAPI* wglDXLockObjectsNV)(HANDLE, GLint, HANDLE*) = nullptr;
    BOOL(WINAPI* wglDXUnlockObjectsNV)(HANDLE, GLint, HANDLE*) = nullptr;
    void(WINAPI* glGenFramebuffers)(GLsizei, GLuint*) = nullptr;
    void(WINAPI* glDeleteFramebuffers)(GLsizei, const GLuint*) = nullptr;
    void(WINAPI* glBindFramebuffer)(GLenum, GLuint) = nullptr;
    void(WINAPI* glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint) = nullptr;
    GLenum(WINAPI* glCheckFramebufferStatus)(GLenum) = nullptr;
    void(WINAPI* glBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) = nullptr;
    BOOL(WINAPI* wglGetPixelFormatAttribivARB)(HDC, int, int, UINT, const int*, int*) = nullptr;
    void(WINAPI* glGenRenderbuffers)(GLsizei, GLuint*) = nullptr;
    void(WINAPI* glDeleteRenderbuffers)(GLsizei, const GLuint*) = nullptr;
    void(WINAPI* glBindRenderbuffer)(GLenum, GLuint) = nullptr;
    void(WINAPI* glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei) = nullptr;
    void(WINAPI* glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint) = nullptr;
    bool exportsLoaded = false;
} gl;

template <class F> void Load(HMODULE m, F& f, const char* name) { f = reinterpret_cast<F>(GetProcAddress(m, name)); }
template <class F> void LoadExt(F& f, const char* name) {
    PROC p = gl.wglGetProcAddress(name);
    const auto v = reinterpret_cast<intptr_t>(p);
    f = (v == 0 || v == 1 || v == 2 || v == 3 || v == -1) ? nullptr : reinterpret_cast<F>(p);
}

using SwapFn = BOOL(WINAPI*)(HDC);
SwapFn g_origSwapBuffers = nullptr, g_origWglSwapBuffers = nullptr;

// ---- capture state ------------------------------------------------------------------------------------

struct GlCapture {
    HGLRC ctx = nullptr;         // context the objects below belong to
    HANDLE interop = nullptr;
    ComPtr<ID3D11Device> dev;
    D11Set d11;
    // WGL_NV_DX_interop cannot register NT-handle shared textures (ERROR_OPEN_FAILED on NVIDIA): GL blits
    // into this plain texture, then Direct3D 11 copies it to the shared slot.
    ComPtr<ID3D11Texture2D> stage;
    GLuint tex = 0, fbo = 0;
    HANDLE obj = nullptr;
    DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM;   // from the window's pixel format: 8-bit, 10-bit or FP16 (scRGB)
    // multisampled default framebuffer: resolved here first (a resolving blit cannot also flip)
    GLuint resolveFbo = 0, resolveRb = 0;
    UINT w = 0, h = 0;
    uint32_t next = 0;
    bool releasePending = false;
    HGLRC unsupported = nullptr;   // context without WGL_NV_DX_interop2 (error reported once)
} g_gl;

// On the GL thread with the context current (else the GL names are left alone: deleting them in another
// context could delete the game's own objects).
void DestroyGl() {
    const bool current = g_gl.ctx && gl.wglGetCurrentContext && gl.wglGetCurrentContext() == g_gl.ctx;
    if (current) {
        if (g_gl.obj) gl.wglDXUnregisterObjectNV(g_gl.interop, g_gl.obj);
        if (g_gl.fbo) gl.glDeleteFramebuffers(1, &g_gl.fbo);
        if (g_gl.tex) gl.glDeleteTextures(1, &g_gl.tex);
        if (g_gl.resolveFbo) gl.glDeleteFramebuffers(1, &g_gl.resolveFbo);
        if (g_gl.resolveRb) gl.glDeleteRenderbuffers(1, &g_gl.resolveRb);
        if (g_gl.interop) gl.wglDXCloseDeviceNV(g_gl.interop);
    }
    ReleaseD11Set(g_gl.d11);
    const HGLRC unsupported = g_gl.unsupported;
    g_gl = GlCapture{};
    g_gl.unsupported = unsupported;
    SetHolding(Path::Gl, false);
}

UINT VendorId(const char* vendor) {
    if (!vendor) return 0;
    if (strstr(vendor, "NVIDIA")) return 0x10DE;
    if (strstr(vendor, "ATI") || strstr(vendor, "AMD")) return 0x1002;
    if (strstr(vendor, "Intel")) return 0x8086;
    return 0;
}

bool Setup(HDC dc, HGLRC ctx, UINT w, UINT h) {
    DestroyGl();
    if (g_gl.unsupported == ctx) return false;
    // extension entry points belong to the context: loaded with it current
    LoadExt(gl.wglGetExtensionsStringARB, "wglGetExtensionsStringARB");
    const char* exts = gl.wglGetExtensionsStringARB ? gl.wglGetExtensionsStringARB(dc) : nullptr;
    LoadExt(gl.wglDXOpenDeviceNV, "wglDXOpenDeviceNV");
    LoadExt(gl.wglDXCloseDeviceNV, "wglDXCloseDeviceNV");
    LoadExt(gl.wglDXRegisterObjectNV, "wglDXRegisterObjectNV");
    LoadExt(gl.wglDXUnregisterObjectNV, "wglDXUnregisterObjectNV");
    LoadExt(gl.wglDXLockObjectsNV, "wglDXLockObjectsNV");
    LoadExt(gl.wglDXUnlockObjectsNV, "wglDXUnlockObjectsNV");
    LoadExt(gl.glGenFramebuffers, "glGenFramebuffers");
    LoadExt(gl.glDeleteFramebuffers, "glDeleteFramebuffers");
    LoadExt(gl.glBindFramebuffer, "glBindFramebuffer");
    LoadExt(gl.glFramebufferTexture2D, "glFramebufferTexture2D");
    LoadExt(gl.glCheckFramebufferStatus, "glCheckFramebufferStatus");
    LoadExt(gl.glBlitFramebuffer, "glBlitFramebuffer");
    LoadExt(gl.wglGetPixelFormatAttribivARB, "wglGetPixelFormatAttribivARB");
    LoadExt(gl.glGenRenderbuffers, "glGenRenderbuffers");
    LoadExt(gl.glDeleteRenderbuffers, "glDeleteRenderbuffers");
    LoadExt(gl.glBindRenderbuffer, "glBindRenderbuffer");
    LoadExt(gl.glRenderbufferStorage, "glRenderbufferStorage");
    LoadExt(gl.glFramebufferRenderbuffer, "glFramebufferRenderbuffer");
    if (!exts || !strstr(exts, "WGL_NV_DX_interop2") || !gl.wglDXOpenDeviceNV || !gl.wglDXRegisterObjectNV || !gl.wglDXLockObjectsNV ||
        !gl.glBlitFramebuffer || !gl.glGenFramebuffers || !gl.glFramebufferTexture2D || !gl.glBindFramebuffer) {
        g_gl.unsupported = ctx;
        SetError(L"OpenGL: the driver has no WGL_NV_DX_interop2");
        return false;
    }
    g_gl.ctx = ctx;
    SetHolding(Path::Gl, true);
    g_gl.dev = CreateDeviceOn(nullptr, VendorId(reinterpret_cast<const char*>(gl.glGetString(GL_VENDOR))));
    if (!g_gl.dev) { SetError(L"OpenGL: no Direct3D 11 device for the interop"); return false; }
    g_gl.interop = gl.wglDXOpenDeviceNV(g_gl.dev.Get());
    if (!g_gl.interop) { SetError(L"OpenGL: wglDXOpenDeviceNV failed"); return false; }
    // the window's pixel format: FP16 (scRGB HDR), 10-bit or 8-bit; multisampled or not
    int samples = 0;
    g_gl.fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (gl.wglGetPixelFormatAttribivARB) {
        const int attrs[] = {WGL_PIXEL_TYPE_ARB, WGL_RED_BITS_ARB, WGL_SAMPLES_ARB};
        int vals[3] = {};
        if (gl.wglGetPixelFormatAttribivARB(dc, GetPixelFormat(dc), 0, 3, attrs, vals)) {
            if (vals[0] == WGL_TYPE_RGBA_FLOAT_ARB) g_gl.fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
            else if (vals[1] == 10) g_gl.fmt = DXGI_FORMAT_R10G10B10A2_UNORM;
            samples = vals[2];
        }
    } else {
        GLint prev = 0;
        gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev);
        gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        gl.glGetIntegerv(GL_SAMPLES, &samples);
        gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(prev));
    }
    const GLenum internal = g_gl.fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ? GL_RGBA16F : g_gl.fmt == DXGI_FORMAT_R10G10B10A2_UNORM ? GL_RGB10_A2 : GL_RGBA8;
    if (!CreateD11Set(g_gl.dev.Get(), w, h, g_gl.fmt, g_gl.d11)) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = g_gl.fmt;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(g_gl.dev->CreateTexture2D(&td, nullptr, &g_gl.stage))) { SetError(L"OpenGL: could not create the interop texture"); return false; }
    gl.glGenTextures(1, &g_gl.tex);
    gl.glGenFramebuffers(1, &g_gl.fbo);
    GLint prevDraw = 0;
    gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDraw);
    const wchar_t* fail = nullptr;
    DWORD code = 0;
    g_gl.obj = gl.wglDXRegisterObjectNV(g_gl.interop, g_gl.stage.Get(), g_gl.tex, GL_TEXTURE_2D, WGL_ACCESS_WRITE_DISCARD_NV);
    if (!g_gl.obj) {
        fail = L"register";
        code = GetLastError();
    } else if (!gl.wglDXLockObjectsNV(g_gl.interop, 1, &g_gl.obj)) {
        fail = L"lock";
        code = GetLastError();
    } else {
        gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_gl.fbo);
        gl.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_gl.tex, 0);
        if (gl.glCheckFramebufferStatus) {
            code = gl.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
            if (code != GL_FRAMEBUFFER_COMPLETE) fail = L"framebuffer";
        }
        gl.wglDXUnlockObjectsNV(g_gl.interop, 1, &g_gl.obj);
    }
    if (!fail && samples > 1) {
        if (!gl.glGenRenderbuffers || !gl.glRenderbufferStorage || !gl.glFramebufferRenderbuffer || !gl.glBindRenderbuffer) {
            fail = L"multisample resolve";
        } else {
            GLint prevRb = 0;
            gl.glGetIntegerv(GL_RENDERBUFFER_BINDING, &prevRb);
            gl.glGenRenderbuffers(1, &g_gl.resolveRb);
            gl.glBindRenderbuffer(GL_RENDERBUFFER, g_gl.resolveRb);
            gl.glRenderbufferStorage(GL_RENDERBUFFER, internal, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
            gl.glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(prevRb));
            gl.glGenFramebuffers(1, &g_gl.resolveFbo);
            gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_gl.resolveFbo);
            gl.glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g_gl.resolveRb);
            if (gl.glCheckFramebufferStatus) {
                code = gl.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
                if (code != GL_FRAMEBUFFER_COMPLETE) fail = L"resolve framebuffer";
            }
        }
    }
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(prevDraw));
    if (fail) {
        wchar_t msg[160];
        swprintf_s(msg, L"OpenGL: could not share the textures with Direct3D (%s, 0x%lX)", fail, code);
        SetError(msg);
        return false;
    }
    g_gl.w = w;
    g_gl.h = h;
    SetColorSpace(g_gl.fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    Publish(gc::kApiOpenGL, g_gl.d11);
    return true;
}

void Capture(HDC dc, HGLRC ctx, HWND wnd) {
    RECT r{};
    GetClientRect(wnd, &r);
    const UINT w = static_cast<UINT>(r.right - r.left), h = static_cast<UINT>(r.bottom - r.top);
    if (w < 2 || h < 2) return;
    if (g_gl.ctx != ctx || g_gl.w != w || g_gl.h != h || !g_gl.d11)
        if (!Setup(dc, ctx, w, h)) { DestroyGl(); return; }
    const uint32_t slot = g_gl.next;
    g_gl.next = (g_gl.next + 1) % gc::kSlots;
    if (!gl.wglDXLockObjectsNV(g_gl.interop, 1, &g_gl.obj)) return;
    GLint prevRead = 0, prevDraw = 0, prevReadBuf = GL_BACK;
    gl.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
    gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDraw);
    gl.glGetIntegerv(GL_READ_BUFFER, &prevReadBuf);
    const GLboolean scissor = gl.glIsEnabled(GL_SCISSOR_TEST), srgb = gl.glIsEnabled(GL_FRAMEBUFFER_SRGB);
    while (gl.glGetError() != GL_NO_ERROR) {}
    if (scissor) gl.glDisable(GL_SCISSOR_TEST);
    if (srgb) gl.glDisable(GL_FRAMEBUFFER_SRGB);
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    gl.glReadBuffer(GL_BACK);
    const GLint iw = static_cast<GLint>(w), ih = static_cast<GLint>(h);
    if (g_gl.resolveFbo) {   // multisampled: resolve first (same rectangle), then flip from the resolved copy
        gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_gl.resolveFbo);
        gl.glBlitFramebuffer(0, 0, iw, ih, 0, 0, iw, ih, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, g_gl.resolveFbo);
    }
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_gl.fbo);
    // GL rows go bottom-up: flipped here, so the shared texture is top-down like Direct3D
    gl.glBlitFramebuffer(0, 0, iw, ih, 0, ih, iw, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    const bool ok = gl.glGetError() == GL_NO_ERROR;
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(prevRead));
    gl.glReadBuffer(static_cast<GLenum>(prevReadBuf));
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(prevDraw));
    if (scissor) gl.glEnable(GL_SCISSOR_TEST);
    if (srgb) gl.glEnable(GL_FRAMEBUFFER_SRGB);
    gl.wglDXUnlockObjectsNV(g_gl.interop, 1, &g_gl.obj);   // GL work done before Direct3D uses it
    if (!ok) return;
    g_gl.d11.ctx->CopyResource(g_gl.d11.tex[slot].Get(), g_gl.stage.Get());
    g_gl.d11.ctx->Signal(g_gl.d11.fence.Get(), ++g_gl.d11.value);
    g_gl.d11.ctx->Flush();
    FrameDone(slot, g_gl.d11.value);
}

void OnSwap(HDC dc) {
    if (!g_hdr || t_inside) return;
    g_hdr->presents = g_hdr->presents + 1;
    if (Idle() && !g_gl.releasePending) return;
    const HGLRC ctx = gl.wglGetCurrentContext ? gl.wglGetCurrentContext() : nullptr;
    if (!ctx || gl.wglGetCurrentDC() != dc) return;   // not a GL swap of the current context
    std::lock_guard<std::mutex> lock(g_mutex);
    t_inside = true;
    const HWND wnd = WindowFromDC(dc);
    const bool go = Admit(Path::Gl, wnd, wnd);
    if (g_gl.releasePending) DestroyGl();
    if (go) Capture(dc, ctx, wnd);
    t_inside = false;
}

BOOL WINAPI HookSwapBuffers(HDC dc) {
    OnSwap(dc);
    return g_origSwapBuffers(dc);
}

BOOL WINAPI HookWglSwapBuffers(HDC dc) {
    OnSwap(dc);
    return g_origWglSwapBuffers(dc);
}

// Points the module's imports of SwapBuffers / wglSwapBuffers at the hooks (on), or back at the originals
// where they still point at ours (off).
// on: put our hook in (first install: over whatever is there; rehook: only over the real function, never over
// a hook that chained in on top of ours while restoring was refused). !on: take ours out.
bool PatchImports(HMODULE m, bool on = true, bool rehook = false) {
    auto* base = reinterpret_cast<BYTE*>(m);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;
    bool patched = false;
    for (auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); desc->Name; ++desc) {
        const char* dll = reinterpret_cast<const char*>(base + desc->Name);
        const bool gdi = _stricmp(dll, "gdi32.dll") == 0, ogl = _stricmp(dll, "opengl32.dll") == 0;
        if ((!gdi && !ogl) || !desc->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            const char* fn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name;
            void* hook = nullptr;
            void* orig = nullptr;
            if (gdi && strcmp(fn, "SwapBuffers") == 0 && g_origSwapBuffers) {
                hook = reinterpret_cast<void*>(&HookSwapBuffers);
                orig = reinterpret_cast<void*>(g_origSwapBuffers);
            }
            if (ogl && strcmp(fn, "wglSwapBuffers") == 0 && g_origWglSwapBuffers) {
                hook = reinterpret_cast<void*>(&HookWglSwapBuffers);
                orig = reinterpret_cast<void*>(g_origWglSwapBuffers);
            }
            if (!hook) continue;
            void* const current = reinterpret_cast<void*>(slots->u1.Function);
            if (on ? (current == hook || (rehook && current != orig)) : current != hook) continue;
            DWORD old = 0;
            if (!VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) continue;
            InterlockedExchangePointer(reinterpret_cast<PVOID*>(&slots->u1.Function), on ? hook : orig);
            VirtualProtect(&slots->u1.Function, sizeof(void*), old, &old);
            patched = true;
        }
    }
    return patched;
}

} // namespace

void ReleaseGl() { g_gl.releasePending = g_gl.ctx != nullptr || g_gl.d11; }

bool GlReleasePending() { return g_gl.releasePending; }

void SetGlHooks(bool on) {
    HMODULE ogl = GetModuleHandleW(L"opengl32.dll");
    if (!ogl || !gl.exportsLoaded || !g_origWglSwapBuffers) return;   // never hooked
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&SetGlHooks), &self);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    MODULEENTRY32W me{sizeof(me)};
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me))
        if (me.hModule != self && me.hModule != ogl && me.hModule != gdi) PatchImports(me.hModule, on, true);
    CloseHandle(snap);
}

bool InstallGlHooks() {
    HMODULE ogl = GetModuleHandleW(L"opengl32.dll");
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    if (!ogl) return false;
    if (!gl.exportsLoaded) {
        Load(ogl, gl.wglGetCurrentContext, "wglGetCurrentContext");
        Load(ogl, gl.wglGetCurrentDC, "wglGetCurrentDC");
        Load(ogl, gl.wglGetProcAddress, "wglGetProcAddress");
        Load(ogl, gl.glGetIntegerv, "glGetIntegerv");
        Load(ogl, gl.glIsEnabled, "glIsEnabled");
        Load(ogl, gl.glEnable, "glEnable");
        Load(ogl, gl.glDisable, "glDisable");
        Load(ogl, gl.glReadBuffer, "glReadBuffer");
        Load(ogl, gl.glGenTextures, "glGenTextures");
        Load(ogl, gl.glDeleteTextures, "glDeleteTextures");
        Load(ogl, gl.glGetString, "glGetString");
        Load(ogl, gl.glGetError, "glGetError");
        gl.exportsLoaded = true;
    }
    if (!gl.wglGetCurrentContext || !gl.wglGetProcAddress || !gl.glGetIntegerv) return false;
    g_origWglSwapBuffers = reinterpret_cast<SwapFn>(GetProcAddress(ogl, "wglSwapBuffers"));
    if (gdi) g_origSwapBuffers = reinterpret_cast<SwapFn>(GetProcAddress(gdi, "SwapBuffers"));
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&InstallGlHooks), &self);
    bool any = false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W me{sizeof(me)};
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me))
        if (me.hModule != self && me.hModule != ogl && me.hModule != gdi) any = PatchImports(me.hModule) || any;
    CloseHandle(snap);
    return any;
}

} // namespace hk
