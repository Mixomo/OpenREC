// OpenRec: Win32 window (Mica backdrop, DirectComposition swap chain) + Dear ImGui front end,
// tray icon, floating control bar, on-screen metrics overlay, plus a headless --selftest mode.
#include "imgui.h"   // before app.h (its global `g` would shadow ImGui's parameter names)
#include "app.h"
#include "controls.h"
#include "fluent.h"
#include "game_capture.h"
#include "layout_check.h"
#include "pawnio.h"
#include "screenshot.h"

#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <mfapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <string>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

using Microsoft::WRL::ComPtr;

IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
int RunSelfTest(int argc, wchar_t** argv);

App g;

namespace {

constexpr int kHotkeyBaseId = 1;   // RegisterHotKey id = kHotkeyBaseId + HotkeyId
constexpr wchar_t kClassName[] = L"OpenRecWindow";

ComPtr<ID3D11Device> g_dev;
ComPtr<ID3D11DeviceContext> g_ctx;
ComPtr<IDXGISwapChain1> g_swap;
ComPtr<ID3D11RenderTargetView> g_rtv;
ComPtr<IDCompositionDevice> g_dcomp;
ComPtr<IDCompositionTarget> g_dtarget;
ComPtr<IDCompositionVisual> g_visual;
UINT g_resizeW = 0, g_resizeH = 0;
float g_dpi = 1.0f;          // monitor DPI scale of the main window
bool g_rebuildUi = false;    // fonts / style must be rebuilt before the next frame
bool g_benchOnStart = false; // --benchmark: run the benchmark once the encoder probe is done
bool g_noWelcome = false;    // --no-welcome: do not show the first-start dialog (screenshots, kiosks)
bool g_mica = false;
ControlBar g_bar;
TrayIcon g_tray;
NoticeWindow g_notice;                     // countdown digits, "recording saved"
std::chrono::steady_clock::time_point g_noticeUntil;
bool g_noticeShown = false;

void StartNow();
void StopRecording();
UINT g_taskbarCreated = 0;

std::string KeyName(uint32_t vk) {
    if (vk == 0) return tr("(ninguno)", "(none)");
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16;
    wchar_t name[64]{};
    if (sc && GetKeyNameTextW(static_cast<LONG>(sc), name, 64) > 0) return ToUtf8(name);
    return "VK " + std::to_string(vk);
}

bool CreateRenderTarget() {
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    return SUCCEEDED(g_dev->CreateRenderTargetView(back.Get(), nullptr, &g_rtv));
}

// A composition swap chain with premultiplied alpha lets the Mica backdrop show through.
bool CreateDeviceAndSwapChain(HWND hwnd) {
    // The GUI only needs shader model 4: older GPUs (feature level 10.x) and the WARP software
    // rasteriser (no GPU driver, remote sessions, VMs) work too.
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, _countof(levels),
                                 D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)) &&
        FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, _countof(levels),
                                 D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)))
        return false;
    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    g_dev.As(&dxgiDev);
    dxgiDev->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&factory));
    RECT rc;
    GetClientRect(hwnd, &rc);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = std::max<LONG>(rc.right, 8);
    sd.Height = std::max<LONG>(rc.bottom, 8);
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(factory->CreateSwapChainForComposition(g_dev.Get(), &sd, nullptr, &g_swap))) return false;
    if (FAILED(DCompositionCreateDevice(dxgiDev.Get(), IID_PPV_ARGS(&g_dcomp))) ||
        FAILED(g_dcomp->CreateTargetForHwnd(hwnd, TRUE, &g_dtarget)) || FAILED(g_dcomp->CreateVisual(&g_visual)))
        return false;
    g_visual->SetContent(g_swap.Get());
    g_dtarget->SetRoot(g_visual.Get());
    g_dcomp->Commit();
    return CreateRenderTarget();
}

void ApplySkin() { fl::LoadSystemTheme(g.s.skin == Skin::OpenRec); }

void SetupUi() {
    fl::Setup(g_dpi * std::clamp<uint32_t>(g.s.uiScale, 50, 250) / 100.0f, g_mica, std::clamp<uint32_t>(g.s.uiFontSize, 70, 160) / 100.0f);
}

void ApplyWindowTheme(HWND hwnd) {
    const BOOL dark = fl::T.dark;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    const int backdrop = 2;   // DWMSBT_MAINWINDOW (Mica)
    g_mica = SUCCEEDED(DwmSetWindowAttribute(hwnd, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &backdrop, sizeof(backdrop)));
    if (GetEnvironmentVariableW(L"OPENREC_NO_MICA", nullptr, 0)) g_mica = false;
    const MARGINS m{-1, -1, -1, -1};
    if (g_mica) DwmExtendFrameIntoClientArea(hwnd, &m);
}

void PollHotkeyCapture() {
    static bool wasDown[256] = {};
    if (g.listening < 0 || g.listening >= kHkCount) {
        for (int vk = 0; vk < 256; ++vk) wasDown[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
        return;
    }
    for (int vk = 0x08; vk <= 0xFE; ++vk) {
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN ||
            (vk >= VK_LSHIFT && vk <= VK_RMENU) || vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON)
            continue;
        const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        const bool pressedNow = down && !wasDown[vk];
        wasDown[vk] = down;
        if (!pressedNow) continue;
        if (vk == VK_ESCAPE) { g.listening = -1; return; }
        if (vk == VK_DELETE || vk == VK_BACK) {   // clear the shortcut
            g.s.hotkeys[g.listening] = Hotkey{};
            g.listening = -1;
            RegisterHotkeys();
            g.s.Save();
            return;
        }
        Hotkey h;
        h.vk = vk;
        if (GetAsyncKeyState(VK_CONTROL) & 0x8000) h.modifiers |= kModControl;
        if (GetAsyncKeyState(VK_MENU) & 0x8000) h.modifiers |= kModAlt;
        if (GetAsyncKeyState(VK_SHIFT) & 0x8000) h.modifiers |= kModShift;
        if ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) h.modifiers |= kModWin;
        g.s.hotkeys[g.listening] = h;
        g.listening = -1;
        g.lastError.clear();
        RegisterHotkeys();
        g.s.Save();
        return;
    }
}

void PollProbe() {
    if (g.probe.valid() && g.probe.wait_for(std::chrono::seconds(0)) == std::future_status::ready) ApplyEncoderProbe(g.hw, g.probe.get());
}

// The window that would be recorded (window mode, not recording), looked up twice a second.
HWND g_previewWindow = nullptr;

void UpdatePreviewTarget(bool recording) {
    static auto last = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    static CaptureMode lastMode = CaptureMode::Display;
    static std::wstring lastExe, lastTitle;
    const auto now = std::chrono::steady_clock::now();
    const bool changed = lastMode != g.s.captureMode || lastExe != g.s.windowExe || lastTitle != g.s.windowTitle;
    if (recording || (!changed && now - last < std::chrono::milliseconds(500) && (!g_previewWindow || IsWindow(g_previewWindow)))) return;
    last = now;
    lastMode = g.s.captureMode;
    lastExe = g.s.windowExe;
    lastTitle = g.s.windowTitle;
    g_previewWindow = g.s.captureMode == CaptureMode::Window ? FindCaptureWindow(g.s.windowExe, g.s.windowTitle) : nullptr;
    // Frame rate of the app that would be recorded; display mode: the app in the foreground.
    DWORD pid = 0;
    if (g_previewWindow) GetWindowThreadProcessId(g_previewWindow, &pid);
    g.tel.SetTarget(pid);
}

// Screen area the on-screen overlay sits in: the recorded (or, not recording, the chosen) window or
// display. Display mode while not recording: the chosen display.
RECT OverlayArea() {
    RECT r{};
    HWND w = g.rec.IsRecording() ? g.rec.CaptureWindow() : g_previewWindow;
    if (w && IsWindow(w) && !IsIconic(w)) {
        if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) return r;
    }
    if (!g.rec.IsRecording() && g.s.captureMode == CaptureMode::Display && g.s.monitorIndex < g.displays.size())
        return g.displays[g.s.monitorIndex].rect;
    if (g.rec.IsRecording()) {
        const uint32_t di = ActiveDisplayIndex();
        if (di < g.displays.size()) return g.displays[di].rect;
    }
    HMONITOR mon = MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    return mi.rcMonitor;
}

// Waits for the next vertical blank of the display showing `area`, so the on-screen panels redraw
// at that display's refresh rate while the main window is hidden. Falls back to a 16 ms wait.
void WaitForDisplayVBlank(const RECT& area) {
    static ComPtr<IDXGIOutput> out;
    static HMONITOR outMonitor = nullptr;
    const HMONITOR mon = MonitorFromRect(&area, MONITOR_DEFAULTTOPRIMARY);
    if (mon != outMonitor) {
        out.Reset();
        outMonitor = mon;
        ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
            ComPtr<IDXGIAdapter1> adapter;
            for (UINT i = 0; !out && factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i, adapter.Reset()) {
                ComPtr<IDXGIOutput> o;
                for (UINT j = 0; adapter->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; ++j, o.Reset()) {
                    DXGI_OUTPUT_DESC d{};
                    if (SUCCEEDED(o->GetDesc(&d)) && d.Monitor == mon) {
                        out = o;
                        break;
                    }
                }
            }
        }
    }
    if (!out || FAILED(out->WaitForVBlank())) {
        outMonitor = nullptr;   // display changed: look it up again next time
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
    }
}

void UpdateTelemetryGpu() {
    static uint64_t lastLuid = ~0ull;
    const uint32_t di = ActiveDisplayIndex();
    if (di >= g.displays.size()) return;
    const DisplayInfo& d = g.displays[di];
    if (d.adapterLuid == lastLuid) return;
    lastLuid = d.adapterLuid;
    g.tel.SetGpu(d.adapterLuid, d.adapterName, d.adapterVendor, d.adapterVram);
}

// True when the foreground window is another app covering all of `mon` (a game in exclusive or borderless
// full screen). Any window of ours drawn over it makes DWM compose that screen: the game loses
// Independent Flip, and with it G-Sync / FreeSync, which some drivers do not resume until the game
// recreates its swap chain.
bool FullscreenAppOn(HMONITOR mon) {
    HWND fg = GetForegroundWindow();
    if (!fg || !mon || IsIconic(fg) || !IsWindowVisible(fg)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) return false;
    wchar_t cls[32] = {};
    GetClassNameW(fg, cls, 32);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd")) return false;
    if (MonitorFromWindow(fg, MONITOR_DEFAULTTONULL) != mon) return false;
    MONITORINFO mi{sizeof(mi)};
    RECT r{};
    if (!GetMonitorInfoW(mon, &mi) || !GetWindowRect(fg, &r)) return false;
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

// The recording-bar shortcut brought the bar back over a full-screen game (until the recording ends).
bool g_barOverGame = false;

// Shortcut: hide the floating bar if it is on screen, otherwise show it (also over a full-screen game).
void ToggleControlBar() {
    if (g_bar.Visible()) {
        if (g_barOverGame) g_barOverGame = false;
        else g.s.controlBar = false;
    } else {
        g.s.controlBar = true;
        g_barOverGame = g.rec.IsRecording();
    }
    g.s.Save();
}

bool PanelsOnScreen() {
    return (g.s.overlayScreen && g.tel.Running()) || g.inputHeld || g.countdownActive;
}

// Background work that runs whether or not the main window is drawn.
void Tick() {
    PollProbe();
    if (g.rec.HasSession() && !g.rec.IsRecording()) StopRecording();   // worker ended on its own: finalise the file
    const bool recording = g.rec.IsRecording();
    g_tray.Update(recording, g.rec.IsPaused());
    // The floating bar steps aside while a full-screen game is in front on its display (it comes back
    // on Alt+Tab, with its shortcut, or always with "Over full-screen games"); the shortcuts and the tray
    // keep working. Never captured either way.
    if (!recording) g_barOverGame = false;
    g_bar.SetVisible(recording && g.s.controlBar &&
                     (g.s.controlsOverGames || g_barOverGame ||
                      !FullscreenAppOn(MonitorFromWindow(g_bar.Hwnd() ? g_bar.Hwnd() : GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY))));

    const bool windowShown = IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd);
    if (!windowShown) g.overlayPageVisible = false;
    const bool needTelemetry = g.s.overlayScreen || (recording && g.s.overlayVideo) || g.overlayPageVisible;
    static auto lastGpuCheck = std::chrono::steady_clock::now();
    if (needTelemetry && !g.tel.Running()) {
        UpdateTelemetryGpu();
        g.tel.Start();
    } else if (!needTelemetry && g.tel.Running()) {
        g.tel.Stop();
    }
    if (g.tel.Running() && std::chrono::steady_clock::now() - lastGpuCheck > std::chrono::seconds(2)) {
        lastGpuCheck = std::chrono::steady_clock::now();
        if (!recording) UpdateTelemetryGpu();
    }

    const auto now = std::chrono::steady_clock::now();
    UpdatePreviewTarget(recording);
    {   // Vulkan layer registered while OpenREC runs with "Game capture" on (any way it changes: switch, preset,
        // import); removed again on exit, so Vulkan programs started with OpenREC closed never load it
        static int registered = -1;
        if (registered != static_cast<int>(g.s.gameCapture)) {
            registered = g.s.gameCapture;
            SetVulkanLayerRegistered(g.s.gameCapture);
        }
    }
    const RECT area = OverlayArea();

    // OpenREC's own window kept out of every capture (also other apps' captures and screenshots).
    static int affinity = -1;
    if (affinity != static_cast<int>(g.s.hideFromCapture)) {
        affinity = static_cast<int>(g.s.hideFromCapture);
        SetWindowDisplayAffinity(g.hwnd, g.s.hideFromCapture ? 0x11 /* WDA_EXCLUDEFROMCAPTURE */ : WDA_NONE);
    }

    // Countdown before a recording: big digits over what is about to be recorded (never captured).
    if (g.countdownActive) {
        const double left = CountdownLeft();
        if (left <= 0) {
            g.countdownActive = false;
            g_notice.Hide();
            g_noticeShown = false;
            StartNow();
        } else {
            std::wstring err;
            if (g_notice.Hwnd() || g_notice.Create(g.inst, err)) {
                const double whole = std::ceil(left);
                g_notice.ShowCountdown(area, static_cast<int>(whole), static_cast<float>(left - (whole - 1.0)));
            }
        }
    } else if (g_noticeShown && now > g_noticeUntil) {
        g_notice.Hide();
        g_noticeShown = false;
    }

    // Metrics overlay on screen, redrawn every tick (the loop runs at the display's refresh rate);
    // while being dragged it is left alone.
    if (g.s.overlayScreen && g.tel.Running()) {
        if (!g.overlayWin.Hwnd()) {
            std::wstring err;
            if (!g.overlayWin.Create(g.inst, err)) g.lastError = ToUtf8(trw(L"Overlay: ", L"Overlay: ") + err);
        }
        g.overlayWin.Panel().SetEditable(g.editPanels);
        if (g.overlayWin.ApplyEdit(area, g.s.ov)) g.s.Save();
        if (!g.overlayWin.Panel().InSizeMove()) g.overlayWin.Show(g.tel.Snapshot(), area, g.s.ov);
    } else {
        g.overlayWin.Hide();
    }

    // Keys / mouse overlay on screen (~60 Hz so keys fade smoothly).
    const bool inputOnScreen = g.s.input.screen && (g.s.input.keys || g.s.input.mouse);
    if (inputOnScreen != g.inputHeld) {
        if (inputOnScreen) InputMonitor::Acquire();
        else InputMonitor::Release();
        g.inputHeld = inputOnScreen;
    }
    if (inputOnScreen) {
        if (!g.inputWin.Hwnd()) {
            std::wstring err;
            if (!g.inputWin.Create(g.inst, err)) g.lastError = ToUtf8(err);
        }
        g.inputWin.Panel().SetEditable(g.editPanels);
        if (g.inputWin.ApplyEdit(area, g.s.input)) g.s.Save();
        if (!g.inputWin.Panel().InSizeMove())
            g.inputWin.Show(InputMonitor::Snapshot(g.s.input.combosOnly, g.s.input.fadeMs), area, g.s.input, g.s.ov);
    } else {
        g.inputWin.Hide();
    }

    // Overlay / cursor / keys settings changed in the UI reach the recording a few times a second.
    static auto lastLive = now;
    if (recording && now - lastLive > std::chrono::milliseconds(250)) {
        lastLive = now;
        g.rec.SetLiveSettings(g.s);
    }

    // Screenshot results.
    if (g.shotPending) {
        const std::wstring r = g.rec.TakeScreenshotResult();
        if (!r.empty()) {
            g.shotPending = false;
            g.shotMessage = r[0] == L'!' ? ToUtf8(r.substr(1)) : ToUtf8(trw(L"Captura guardada: ", L"Screenshot saved: ") + r);
            g.shotMessageTime = ImGui::GetTime();
        } else if (!recording) {
            g.shotPending = false;
        }
    }
    if (g_benchOnStart && !Probing()) {
        g_benchOnStart = false;
        StartBenchmark();
    }
    if (g.benchJob.valid() && g.benchJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        g.benchLast = g.benchJob.get();
        g.benchHasResult = true;
    }
    if (g.exportJob.valid() && g.exportJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        g.exportLast = g.exportJob.get();
        g.exportHasResult = true;
    }
    if (g.shotJob.valid() && g.shotJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto [file, err] = g.shotJob.get();
        g.shotMessage = err.empty() ? ToUtf8(trw(L"Captura guardada: ", L"Screenshot saved: ") + file) : ToUtf8(err);
        g.shotMessageTime = ImGui::GetTime();
    }

    // Idle meters only while the Audio page is on screen.
    if (g.monitor.Active() && (recording || !windowShown || g.page != Page::Audio)) {
        g.monitor.Stop();
        g.monitorSignature.clear();
    }
}

void Render() {
    if (g_resizeW && g_resizeH) {
        g_rtv.Reset();
        g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
        g_resizeW = g_resizeH = 0;
        CreateRenderTarget();
    }
    if (g_rebuildUi) {
        SetupUi();
        ImGui_ImplDX11_InvalidateDeviceObjects();   // the font atlas is rebuilt on the next frame
        g_rebuildUi = false;
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    LayoutCheckBeforeFrame();
    ImGui::NewFrame();
    PollHotkeyCapture();
    DrawUi();
    ImGui::Render();
    // OpenRec skin: a graphite tint over Mica (lighter than plain dark Mica, still translucent).
    const ImVec4 bg = g_mica ? (fl::OpenRecSkin() ? ImVec4(0.16f, 0.16f, 0.175f, 0.55f) : ImVec4(0, 0, 0, 0)) : fl::T.solidBg;
    const float clear[4] = {bg.x * bg.w, bg.y * bg.w, bg.z * bg.w, bg.w};
    ID3D11RenderTargetView* rtv = g_rtv.Get();
    g_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv.Get(), clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    if (LayoutCheckActive()) {
        ComPtr<ID3D11Texture2D> back;
        if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back)))) LayoutCheckAfterRender(g_ctx.Get(), back.Get());
    }
    g_swap->Present(1, 0);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    if (msg == g_taskbarCreated && g_taskbarCreated) {   // Explorer restarted: add the tray icon again
        g_tray.Destroy();
        g_tray.Create(hwnd);
        return 0;
    }
    switch (msg) {
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                g_resizeW = LOWORD(lp);
                g_resizeH = HIWORD(lp);
            }
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            const float s = GetDpiForWindow(hwnd) / 96.0f;
            mm->ptMinTrackSize = POINT{static_cast<LONG>(960 * s), static_cast<LONG>(620 * s)};
            return 0;
        }
        case WM_HOTKEY:
            switch (static_cast<int>(wp) - kHotkeyBaseId) {
                case kHkToggle: StartOrStop(); break;
                case kHkPause: TogglePause(); break;
                case kHkScreenshot: TakeScreenshotNow(); break;
                case kHkMic: ToggleMicMute(); break;
                case kHkOverlay: ToggleOverlay(); break;
                case kHkInputOverlay: ToggleInputOverlay(); break;
                case kHkSound: RunBarAction(BarAction::Sound); break;
                case kHkShowApp: ShowMainWindow(); break;
                case kHkAppSound: RunBarAction(BarAction::AppSound); break;
                case kHkControlBar: ToggleControlBar(); break;
                default: break;
            }
            return 0;
        case WM_DPICHANGED: {
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            g_dpi = HIWORD(wp) / 96.0f;
            g_rebuildUi = true;
            return 0;
        }
        case WM_DISPLAYCHANGE:   // resolution, refresh rate or monitor set changed: fps divisors, sizes
            g.displays = ListDisplays();
            if (g.s.monitorIndex >= g.displays.size()) g.s.monitorIndex = 0;
            break;
        case WM_SETTINGCHANGE:
            if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) {   // light/dark or accent changed
                ApplySkin();
                ApplyWindowTheme(hwnd);
                g_rebuildUi = true;
            }
            break;
        case WM_TRAYICON:
            switch (LOWORD(lp)) {
                case WM_LBUTTONUP:
                case WM_LBUTTONDBLCLK: ShowMainWindow(); break;
                case WM_RBUTTONUP:
                case WM_CONTEXTMENU: g_tray.ShowMenu(); break;
            }
            return 0;
        case WM_COMMAND: {
            const UINT id = LOWORD(wp);
            const bool idle = !g.rec.IsRecording();
            bool save = true;
            switch (id) {
                case kCmdToggle: StartOrStop(); save = false; break;
                case kCmdPause: TogglePause(); save = false; break;
                case kCmdMic: RunBarAction(BarAction::Mic); save = false; break;
                case kCmdSound: RunBarAction(BarAction::Sound); save = false; break;
                case kCmdAppSound: RunBarAction(BarAction::AppSound); save = false; break;
                case kCmdShot: TakeScreenshotNow(); save = false; break;
                case kCmdShow: ShowMainWindow(); save = false; break;
                case kCmdSettings: g.page = Page::Settings; ShowMainWindow(); save = false; break;
                case kCmdOpenFolder: OpenOutputFolder(); save = false; break;
                case kCmdShowLast: ShowLastRecording(); save = false; break;
                case kCmdExit: DestroyWindow(hwnd); return 0;
                case kCmdMetricsScreen: RunBarAction(BarAction::MetricsScreen); save = false; break;
                case kCmdMetricsVideo: RunBarAction(BarAction::MetricsVideo); save = false; break;
                case kCmdKeysScreen: RunBarAction(BarAction::KeysScreen); save = false; break;
                case kCmdKeysVideo: RunBarAction(BarAction::KeysVideo); save = false; break;
                case kCmdMovePanels: RunBarAction(BarAction::MovePanels); save = false; break;
                case kCmdControlBar: g.s.controlBar = !g.s.controlBar; break;
                case kCmdCloseToTray: g.s.closeToTray = !g.s.closeToTray; break;
                case kCmdMinimizeToTray: g.s.minimizeToTray = !g.s.minimizeToTray; break;
                case kCmdStartup: SetStartWithWindows(!StartWithWindows()); save = false; break;
                case kCmdWindowSource:
                    if (idle && !g.s.windowExe.empty()) g.s.captureMode = CaptureMode::Window;
                    break;
                default:
                    if (id >= kCmdKindBase && id < kCmdKindBase + 3 && idle) {
                        g.s.recordKind = static_cast<RecordKind>(id - kCmdKindBase);
                    } else if (id >= kCmdCursorBase && id < kCmdCursorBase + 4) {
                        g.s.cursor = static_cast<CursorMode>(id - kCmdCursorBase);
                        if (g.s.cursor == CursorMode::Show || g.s.cursor == CursorMode::Highlight) g.lastVisibleCursor = g.s.cursor;
                        if (g.rec.IsRecording()) g.rec.SetLiveSettings(g.s);
                    } else if (id >= kCmdEffectBase && id < kCmdEffectBase + 3) {
                        g.s.clickEffect = static_cast<ClickEffect>(id - kCmdEffectBase);
                        if (g.rec.IsRecording()) g.rec.SetLiveSettings(g.s);
                    } else if (id >= kCmdDisplayBase && id < kCmdDisplayBase + 16 && idle) {
                        g.s.captureMode = CaptureMode::Display;
                        g.s.monitorIndex = id - kCmdDisplayBase;
                    } else {
                        save = false;
                    }
                    break;
            }
            if (save) g.s.Save();
            return 0;
        }
        case WM_CLOSE:
            if (g.s.closeToTray) {
                HideToTray();
                g.s.Save();
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == SC_KEYMENU) return 0;
            if ((wp & 0xfff0) == SC_MINIMIZE && g.s.minimizeToTray) {   // minimise to the tray instead of the taskbar
                HideToTray();
                return 0;
            }
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

// ------------------------------------------------------------------ shared helpers (app.h)

// The renderer's device (editor previews are textures on it). Outside the anonymous namespace: app.h declares it.
ID3D11Device* UiDevice() { return g_dev.Get(); }
ID3D11DeviceContext* UiContext() { return g_ctx.Get(); }

bool Probing() { return g.probe.valid(); }

bool BenchmarkRunning() { return g.benchJob.valid(); }

namespace {
const wchar_t* const kPageArgs[] = {L"--page=record", L"--page=video",   L"--page=audio", L"--page=overlay", L"--page=input",
                                    L"--page=hotkeys", L"--page=tools", L"--page=settings", L"--page=hardware", L"--page=trim"};
static_assert(sizeof(kPageArgs) / sizeof(kPageArgs[0]) == static_cast<size_t>(Page::Count));
} // namespace

bool IsElevated() {
    static const bool elevated = [] {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
        TOKEN_ELEVATION e{};
        DWORD len = 0;
        const bool ok = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &len) && e.TokenIsElevated;
        CloseHandle(token);
        return ok;
    }();
    return elevated;
}

// Starts an elevated copy (UAC) on the current page, which waits for this one to end, then closes this one
// the normal way (settings saved, Vulkan layer and sensor helper released).
void RestartAsAdmin() {
    if (IsElevated() || g.rec.IsRecording() || g.restartPending) return;
    g.restartPending = true;
    g.s.Save();
    std::thread([] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::wstring params = std::wstring(L"--wait-pid=") + std::to_wstring(GetCurrentProcessId()) + L" " +
                                    kPageArgs[static_cast<int>(g.page)] + L" --no-welcome";
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_NOASYNC;
        sei.lpVerb = L"runas";
        sei.lpFile = exe;
        sei.lpParameters = params.c_str();
        sei.nShow = SW_SHOWNORMAL;
        const BOOL ok = ShellExecuteExW(&sei);
        // ShellExecuteEx blocks while the UAC prompt is up, hence the thread; the window closes on its own thread
        if (ok) PostMessageW(g.hwnd, WM_COMMAND, kCmdExit, 0);
        else g.restartPending = false;   // prompt cancelled: keep going as before
        CoUninitialize();
    }).detach();
}

void StartBenchmark() {
    if (BenchmarkRunning() || Probing() || g.rec.IsRecording()) return;
    const uint32_t di = ActiveDisplayIndex();
    const DisplayInfo display = di < g.displays.size() ? g.displays[di] : DisplayInfo{};
    g.benchHasResult = false;
    g.benchApplied = false;
    *g.benchProgress = 0.0f;
    auto progress = g.benchProgress;
    // In a child process: a video driver fault while opening encoders cannot close OpenRec.
    g.benchJob = std::async(std::launch::async, [di, display, progress] {
        BenchResult r = RunBenchmarkIsolated(di, progress.get());
        r.display = display;
        r.cpu = g.cpu;
        return r;
    });
}

void ApplyCpuPolicy() { g.cpuTuningText = ApplyCpuTuning(g.s.cpuTuning, g.cpu); }

void StartProbe() {
    g.probe = std::async(std::launch::async, [] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto r = RunEncoderProbe(g.hw);   // read-only use of g.hw; the UI does not rescan meanwhile
        CoUninitialize();
        return r;
    });
}

void RefreshDevices() {
    g.displays = ListDisplays();
    g.renders = ListAudioEndpoints(false);
    g.captures = ListAudioEndpoints(true);
    if (g.s.monitorIndex >= g.displays.size()) g.s.monitorIndex = 0;
}

void RefreshWindows() { g.windows = ListCaptureWindows(); }
void RefreshApps() { g.apps = ListAudioApps(); }

uint32_t ActiveDisplayIndex() {
    if (g.s.captureMode == CaptureMode::Window)
        if (HWND h = g.rec.CaptureWindow() ? g.rec.CaptureWindow() : FindCaptureWindow(g.s.windowExe, g.s.windowTitle))
            return DisplayIndexForWindow(h);
    return g.s.monitorIndex;
}

namespace {
// "Recording saved" on screen when the recording was stopped away from the main window (floating
// bar, shortcut, tray) or ended by itself; never captured.
void ShowStopNotice(RECT area) {
    if (GetForegroundWindow() == g.hwnd && IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd)) return;
    if (!g.s.controlsOverGames && FullscreenAppOn(MonitorFromRect(&area, MONITOR_DEFAULTTOPRIMARY))) return;   // not over a full-screen game unless asked
    std::wstring err;
    if (!g_notice.Hwnd() && !g_notice.Create(g.inst, err)) return;
    const std::wstring st = g.rec.LastStatus();
    const size_t at = st.find(L"Saved: ");
    bool ok = at != std::wstring::npos;
    std::wstring title, detail;
    if (ok) {
        // file names only ("a.mp4" or "a.m4a, b.m4a")
        const std::wstring files = st.substr(at + 7);
        size_t from = 0;
        while (from < files.size()) {
            size_t end = files.find(L", ", from);
            if (end == std::wstring::npos) end = files.size();
            const std::wstring f = files.substr(from, end - from);
            detail += (detail.empty() ? L"" : L", ") + f.substr(f.find_last_of(L'\\') + 1);
            from = end + 2;
        }
        title = trw(L"Grabación guardada", L"Recording saved");
    } else {
        title = trw(L"La grabación no se guardó", L"The recording was not saved");
        detail = st;
    }
    g_notice.ShowMessage(area, ok, title, detail);
    g_noticeUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(ok ? 3500 : 6000);
    g_noticeShown = true;
}

void StopRecording() {
    const RECT area = OverlayArea();   // before the recorder lets go of the window
    g.rec.Stop();
    ShowStopNotice(area);
}
} // namespace

double CountdownLeft() {
    if (!g.countdownActive) return 0;
    return std::max(0.0, std::chrono::duration<double>(g.countdownEnd - std::chrono::steady_clock::now()).count());
}

void CancelCountdown() {
    g.countdownActive = false;
    g_notice.Hide();
    g_noticeShown = false;
}

void StartOrStop() {
    if (g.rec.IsRecording()) {
        StopRecording();
        return;
    }
    if (g.countdownActive) {   // pressed again during the countdown: cancel
        CancelCountdown();
        return;
    }
    if (Probing() || BenchmarkRunning()) return;   // encoders are being tested
    if (g.s.countdown > 0) {
        g.countdownActive = true;
        g.countdownEnd = std::chrono::steady_clock::now() + std::chrono::seconds(g.s.countdown);
        return;
    }
    StartNow();
}

namespace {
void StartNow() {
    if (g.rec.IsRecording() || Probing() || BenchmarkRunning()) return;
    g.lastError.clear();
    g.monitor.Stop();        // the recorder opens the audio devices itself
    g.monitorSignature.clear();
    UpdateTelemetryGpu();
    if (g.s.overlayVideo && !g.tel.Running()) g.tel.Start();
    std::wstring err;
    if (!g.rec.Start(g.s, g.hw, &g.tel, err)) {
        g.lastError = ToUtf8(err);
        ShowMainWindow();
    } else {
        g.s.Save();
    }
}
} // namespace

void TogglePause() {
    if (g.rec.IsRecording()) g.rec.SetPaused(!g.rec.IsPaused());
}

void ToggleMicMute() { RunBarAction(BarAction::Mic); }

namespace {
bool AllMuted(bool inputs) {
    bool any = false;
    for (const auto& src : g.s.audioSources) {
        if ((src.kind == AudioSourceKind::Input) != inputs) continue;
        any = true;
        if (!src.muted) return false;
    }
    return any;
}
bool HasSources(bool inputs) {
    for (const auto& src : g.s.audioSources)
        if ((src.kind == AudioSourceKind::Input) == inputs) return true;
    return false;
}
// Mutes / unmutes the input sources (inputs = true) or the output and app sources, live.
void SetMuted(bool inputs, bool muted) {
    AudioMixer* live = g.rec.Mixer();
    for (size_t i = 0; i < g.s.audioSources.size(); ++i) {
        auto& src = g.s.audioSources[i];
        if ((src.kind == AudioSourceKind::Input) != inputs) continue;
        src.muted = muted;
        if (live) live->SetGain(i, src.gainDb, src.muted);
        if (g.monitor.Active()) g.monitor.SetGain(i, src.gainDb, src.muted);
    }
    (inputs ? g.micMuted : g.soundMuted) = muted;
}
// Application sources of the captured app: those that follow the captured window (no exe set) or
// name its exe; when none does (display capture, another app), every application source.
std::vector<size_t> CapturedAppSources() {
    std::vector<size_t> all, own;
    const bool window = g.s.captureMode == CaptureMode::Window;
    for (size_t i = 0; i < g.s.audioSources.size(); ++i) {
        const auto& src = g.s.audioSources[i];
        if (src.kind != AudioSourceKind::App) continue;
        all.push_back(i);
        if (window && (src.deviceId.empty() || _wcsicmp(src.deviceId.c_str(), g.s.windowExe.c_str()) == 0)) own.push_back(i);
    }
    return own.empty() ? all : own;
}
bool CapturedAppMuted() {
    const auto list = CapturedAppSources();
    if (list.empty()) return false;
    for (size_t i : list)
        if (!g.s.audioSources[i].muted) return false;
    return true;
}
void SetCapturedAppMuted(bool muted) {
    AudioMixer* live = g.rec.Mixer();
    for (size_t i : CapturedAppSources()) {
        auto& src = g.s.audioSources[i];
        src.muted = muted;
        if (live) live->SetGain(i, src.gainDb, src.muted);
        if (g.monitor.Active()) g.monitor.SetGain(i, src.gainDb, src.muted);
    }
}
bool PointerVisible(CursorMode m) { return m == CursorMode::Show || m == CursorMode::Highlight; }
} // namespace

bool BarActionAvailable(BarAction a) {
    if (BarActionVideoOnly(a) && !HasVideo(g.s.recordKind)) return false;
    switch (a) {
        case BarAction::Mic: return HasAudio(g.s.recordKind) && HasSources(true);
        case BarAction::Sound: return HasAudio(g.s.recordKind) && HasSources(false);
        case BarAction::AppSound: return HasAudio(g.s.recordKind) && !CapturedAppSources().empty();
        case BarAction::MovePanels: return g.s.overlayScreen || g.s.input.screen;
        default: return true;
    }
}

bool BarActionOn(BarAction a) {
    switch (a) {
        case BarAction::Mic: return AllMuted(true);
        case BarAction::Sound: return AllMuted(false);
        case BarAction::AppSound: return CapturedAppMuted();
        case BarAction::Cursor: return PointerVisible(g.s.cursor);
        case BarAction::CursorStyle: return g.s.cursor != CursorMode::Show;
        case BarAction::KeysVideo: return g.s.input.video;
        case BarAction::KeysScreen: return g.s.input.screen;
        case BarAction::MetricsVideo: return g.s.overlayVideo;
        case BarAction::MetricsScreen: return g.s.overlayScreen;
        case BarAction::MovePanels: return g.editPanels;
        default: return false;
    }
}

std::string BarActionState(BarAction a) {
    auto onOff = [](bool on) { return std::string(on ? tr("activado", "on") : tr("desactivado", "off")); };
    switch (a) {
        case BarAction::Mic:
        case BarAction::Sound:
        case BarAction::AppSound: return BarActionOn(a) ? tr("silenciado", "muted") : tr("activo", "live");
        case BarAction::Cursor: return BarActionOn(a) ? tr("visible", "shown") : tr("oculto", "hidden");
        case BarAction::CursorStyle:
            switch (g.s.cursor) {
                case CursorMode::Show: return tr("normal", "normal");
                case CursorMode::Highlight: return tr("resaltado", "highlighted");
                case CursorMode::ClicksOnly: return tr("solo clics", "clicks only");
                default: return tr("oculto", "hidden");
            }
        case BarAction::KeysVideo:
        case BarAction::KeysScreen:
        case BarAction::MetricsVideo:
        case BarAction::MetricsScreen:
        case BarAction::MovePanels: return onOff(BarActionOn(a));
        default: return "";
    }
}

void RunBarAction(BarAction a) {
    if (!BarActionAvailable(a)) return;
    switch (a) {
        case BarAction::Mic: SetMuted(true, !AllMuted(true)); break;
        case BarAction::Sound: SetMuted(false, !AllMuted(false)); break;
        case BarAction::AppSound: SetCapturedAppMuted(!CapturedAppMuted()); break;
        case BarAction::Screenshot: TakeScreenshotNow(); return;
        case BarAction::Cursor:
            if (PointerVisible(g.s.cursor)) {
                g.lastVisibleCursor = g.s.cursor;
                g.s.cursor = CursorMode::Hide;
            } else {
                g.s.cursor = g.lastVisibleCursor;
            }
            break;
        case BarAction::CursorStyle: {
            static const CursorMode order[] = {CursorMode::Show, CursorMode::Highlight, CursorMode::ClicksOnly, CursorMode::Hide};
            size_t i = 0;
            while (i < std::size(order) && order[i] != g.s.cursor) ++i;
            g.s.cursor = order[(i + 1) % std::size(order)];
            if (PointerVisible(g.s.cursor)) g.lastVisibleCursor = g.s.cursor;
            break;
        }
        case BarAction::KeysVideo:
            g.s.input.video = !g.s.input.video;
            if (g.s.input.video && !g.s.input.keys && !g.s.input.mouse) g.s.input.keys = g.s.input.mouse = true;
            break;
        case BarAction::KeysScreen:
            g.s.input.screen = !g.s.input.screen;
            if (g.s.input.screen && !g.s.input.keys && !g.s.input.mouse) g.s.input.keys = g.s.input.mouse = true;
            break;
        case BarAction::MetricsVideo: g.s.overlayVideo = !g.s.overlayVideo; break;
        case BarAction::MetricsScreen: g.s.overlayScreen = !g.s.overlayScreen; break;
        case BarAction::MovePanels: g.editPanels = !g.editPanels; return;
        case BarAction::OpenApp: ShowMainWindow(); return;
        default: return;
    }
    if (g.rec.IsRecording()) g.rec.SetLiveSettings(g.s);   // reaches the next frame
    g.s.Save();
}

void RegisterHotkeys() {
    for (int i = 0; i < kHkCount; ++i) UnregisterHotKey(g.hwnd, kHotkeyBaseId + i);
    for (int i = 0; i < kHkCount; ++i) {
        const Hotkey& h = g.s.hotkeys[i];
        g.hotkeyFailed[i] = h.vk && !RegisterHotKey(g.hwnd, kHotkeyBaseId + i, h.modifiers | MOD_NOREPEAT, h.vk);
        if (g.hotkeyFailed[i])
            g.lastError = std::string(tr("Otra aplicación ya usa el atajo de \"", "Another application already uses the shortcut for \"")) +
                          HotkeyName(static_cast<HotkeyId>(i)) + "\" (" + HotkeyText(h) + ")";
    }
}

void TakeScreenshotNow() {
    if (g.rec.IsRecording() && HasVideo(g.s.recordKind)) {   // the recorder grabs the next frame
        g.rec.RequestScreenshot();
        g.shotPending = true;
        return;
    }
    if (g.shotJob.valid()) return;   // one at a time
    const Settings s = g.s;
    g.shotJob = std::async(std::launch::async, [s] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::wstring file, err;
        TakeScreenshot(s, file, err);
        CoUninitialize();
        return std::make_pair(file, err);
    });
}

void ToggleOverlay() {
    g.s.overlayScreen = !g.s.overlayScreen;
    g.s.Save();
}

void ToggleInputOverlay() {
    g.s.input.screen = !g.s.input.screen;
    g.s.Save();
}

void RequestUiRebuild() {
    SetLang(g.s.ResolvedLang());
    if (g.cpu.threads) ApplyCpuPolicy();   // its description is kept as text: redo it in the new language
    ApplySkin();
    ApplyWindowTheme(g.hwnd);
    g_rebuildUi = true;
}

void ShowMainWindow() {
    ShowWindow(g.hwnd, IsIconic(g.hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g.hwnd);
}

void HideToTray() {
    ShowWindow(g.hwnd, SW_HIDE);
    static bool told = false;   // once per run, so it is clear OpenRec did not exit
    if (!told) {
        told = true;
        g_tray.Notify(L"OpenREC",
                      trw(L"OpenREC sigue en la bandeja, con los atajos activos. Clic en el icono para abrirlo; clic derecho para más opciones.",
                          L"OpenREC keeps running in the tray with its shortcuts. Click the icon to open it; right-click for more options."));
    }
}

namespace {
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
std::wstring StartupCommand() {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return L"\"" + std::wstring(exe) + L"\" --tray";
}
} // namespace

bool StartWithWindows() {
    wchar_t buf[1024] = {};
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"OpenRec", RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return false;
    return _wcsicmp(buf, StartupCommand().c_str()) == 0;   // an entry for another copy does not count
}

void SetStartWithWindows(bool on) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    if (on) {
        const std::wstring cmd = StartupCommand();
        RegSetValueExW(key, L"OpenRec", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, L"OpenRec");
    }
    RegCloseKey(key);
}

void OpenOutputFolder() {
    ShellExecuteW(g.hwnd, L"open", g.s.ResolvedOutputDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void ShowLastRecording() {
    const std::wstring last = g.rec.CurrentFile();
    if (last.empty() || GetFileAttributesW(last.c_str()) == INVALID_FILE_ATTRIBUTES) { OpenOutputFolder(); return; }
    const std::wstring args = L"/select,\"" + last + L"\"";
    ShellExecuteW(g.hwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

std::string HotkeyText(const Hotkey& h) {
    if (h.vk == 0) return tr("(ninguno)", "(none)");
    std::string s;
    if (h.modifiers & kModControl) s += "Ctrl + ";
    if (h.modifiers & kModAlt) s += "Alt + ";
    if (h.modifiers & kModShift) s += tr("Mayús + ", "Shift + ");
    if (h.modifiers & kModWin) s += "Win + ";
    return s + KeyName(h.vk);
}

bool PickFolder(std::wstring& folder) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(trw(L"Carpeta de salida", L"Output folder"));
    if (FAILED(dlg->Show(g.hwnd))) return false;
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return false;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return false;
    folder = path;
    CoTaskMemFree(path);
    return true;
}

bool PickMediaFile(std::wstring& file) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    const COMDLG_FILTERSPEC filters[] = {{L"Vídeo / audio", L"*.mp4;*.m4a;*.mpg;*.mpeg;*.ts;*.m2ts;*.mov;*.wav;*.flac;*.mp3;*.ac3"}, {L"*.*", L"*.*"}};
    dlg->SetFileTypes(2, filters);
    dlg->SetTitle(trw(L"Elegir una grabación", L"Choose a recording"));
    ComPtr<IShellItem> folder;
    if (SUCCEEDED(SHCreateItemFromParsingName(g.s.ResolvedOutputDir().c_str(), nullptr, IID_PPV_ARGS(&folder)))) dlg->SetFolder(folder.Get());
    if (FAILED(dlg->Show(g.hwnd))) return false;
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return false;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return false;
    file = path;
    CoTaskMemFree(path);
    return true;
}

namespace {
const COMDLG_FILTERSPEC kSettingsFilter[] = {{L"OpenREC (*.ini)", L"*.ini"}, {L"*.*", L"*.*"}};

std::wstring DialogPath(IFileDialog* dlg) {
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return L"";
    std::wstring p = path;
    CoTaskMemFree(path);
    return p;
}
}  // namespace

void ExportSettingsFile() {
    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    dlg->SetFileTypes(2, kSettingsFilter);
    dlg->SetDefaultExtension(L"ini");
    dlg->SetFileName(L"OpenREC-settings.ini");
    dlg->SetTitle(trw(L"Exportar configuración", L"Export settings"));
    if (FAILED(dlg->Show(g.hwnd))) return;
    const std::wstring path = DialogPath(dlg.Get());
    if (path.empty()) return;
    g.settingsIoOk = g.s.SaveTo(path);
    g.settingsIoMessage = g.settingsIoOk ? std::string(tr("Exportada a ", "Exported to ")) + ToUtf8(path)
                                         : std::string(tr("No se pudo escribir ", "Could not write ")) + ToUtf8(path);
}

// Replaces the configuration (import, preset) and applies everything that is not read live.
void ApplyLoadedSettings(Settings s) {
    s.firstRunDone = true;   // never bring the welcome dialog back
    g.s = s;
    g.s.Save();
    RegisterHotkeys();
    ApplyCpuPolicy();
    RequestUiRebuild();      // language, skin, scale and text size
}

void ImportSettingsFile() {
    if (g.rec.IsRecording()) return;
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    dlg->SetFileTypes(2, kSettingsFilter);
    dlg->SetTitle(trw(L"Importar configuración", L"Import settings"));
    if (FAILED(dlg->Show(g.hwnd))) return;
    const std::wstring path = DialogPath(dlg.Get());
    if (path.empty()) return;
    bool isOpenRec = false;
    Settings s = Settings::LoadFrom(path, &isOpenRec);
    if (!isOpenRec) {
        g.settingsIoOk = false;
        g.settingsIoMessage = std::string(tr("No es un archivo de configuración de OpenREC: ", "Not an OpenREC settings file: ")) + ToUtf8(path);
        return;
    }
    s.preset.clear();
    ApplyLoadedSettings(s);
    g.settingsIoOk = true;
    g.settingsIoMessage = std::string(tr("Importada desde ", "Imported from ")) + ToUtf8(path);
}

// ---- user presets

namespace {
std::wstring PresetDir() {
    std::wstring dir = SettingsFilePath();
    dir = dir.substr(0, dir.find_last_of(L'\\') + 1) + L"presets";
    return dir;
}

// A name usable as a file name: no path characters, trimmed, at most 60 characters.
std::wstring CleanPresetName(const std::wstring& name) {
    std::wstring r;
    for (wchar_t c : name)
        if (c >= 32 && !wcschr(L"\\/:*?\"<>|", c)) r += c;
    while (!r.empty() && (r.back() == L' ' || r.back() == L'.')) r.pop_back();
    while (!r.empty() && r.front() == L' ') r.erase(r.begin());
    if (r.size() > 60) r.resize(60);
    return r;
}

std::wstring PresetPath(const std::wstring& name) { return PresetDir() + L"\\" + name + L".ini"; }
} // namespace

std::vector<std::wstring> ListPresets() {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((PresetDir() + L"\\*.ini").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring n = fd.cFileName;
            names.push_back(n.substr(0, n.size() - 4));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    return names;
}

bool SavePreset(const std::wstring& rawName) {
    const std::wstring name = CleanPresetName(rawName);
    if (name.empty()) return false;
    CreateDirectoryW(PresetDir().c_str(), nullptr);
    g.s.preset = name;
    if (!g.s.SaveTo(PresetPath(name))) {
        g.settingsIoOk = false;
        g.settingsIoMessage = std::string(tr("No se pudo guardar el preset ", "Could not save the preset ")) + ToUtf8(name);
        return false;
    }
    g.s.Save();
    g.settingsIoOk = true;
    g.settingsIoMessage = std::string(tr("Preset guardado: ", "Preset saved: ")) + ToUtf8(name);
    return true;
}

bool LoadPreset(const std::wstring& name) {
    if (g.rec.IsRecording() || g.countdownActive) return false;
    bool isOpenRec = false;
    Settings s = Settings::LoadFrom(PresetPath(name), &isOpenRec);
    if (!isOpenRec) {
        g.settingsIoOk = false;
        g.settingsIoMessage = std::string(tr("No se pudo leer el preset ", "Could not read the preset ")) + ToUtf8(name);
        return false;
    }
    s.preset = name;
    ApplyLoadedSettings(s);
    g.settingsIoOk = true;
    g.settingsIoMessage = std::string(tr("Preset aplicado: ", "Preset applied: ")) + ToUtf8(name);
    return true;
}

bool LoadDefaultPreset() {
    if (g.rec.IsRecording() || g.countdownActive) return false;
    Settings s;   // the defaults
    const Settings& cur = g.s;
    s.outputDir = cur.outputDir;
    s.language = cur.language;
    s.uiScale = cur.uiScale;
    s.uiFontSize = cur.uiFontSize;
    s.skin = cur.skin;
    s.pawnioAutoStart = cur.pawnioAutoStart;
    s.closeToTray = cur.closeToTray;
    s.minimizeToTray = cur.minimizeToTray;
    for (int i = 0; i < kHkCount; ++i) s.hotkeys[i] = cur.hotkeys[i];
    s.preset = kDefaultPreset;
    ApplyLoadedSettings(s);
    g.settingsIoOk = true;
    g.settingsIoMessage = tr("Preset aplicado: Predeterminado", "Preset applied: Default");
    return true;
}

bool DeletePreset(const std::wstring& name) {
    if (!DeleteFileW(PresetPath(name).c_str())) return false;
    if (g.s.preset == name) {
        g.s.preset.clear();
        g.s.Save();
    }
    g.settingsIoOk = true;
    g.settingsIoMessage = std::string(tr("Preset eliminado: ", "Preset deleted: ")) + ToUtf8(name);
    return true;
}

bool RenamePreset(const std::wstring& from, const std::wstring& rawTo) {
    const std::wstring to = CleanPresetName(rawTo);
    if (to.empty() || to == from) return false;
    if (!MoveFileW(PresetPath(from).c_str(), PresetPath(to).c_str())) {
        g.settingsIoOk = false;
        g.settingsIoMessage = std::string(tr("Ya hay un preset con ese nombre: ", "There already is a preset with that name: ")) + ToUtf8(to);
        return false;
    }
    if (g.s.preset == from) {
        g.s.preset = to;
        g.s.Save();
    }
    return true;
}

void StartExport() {
    if (g.exportJob.valid() || g.exportInput.empty()) return;
    ExportRequest q;
    q.input = g.exportInput;
    q.what = g.exportWhat;
    q.format = g.exportFormat;
    q.aacKbps = g.s.aacBitrateKbps;
    q.ac3Kbps = g.exportAc3Kbps;
    q.gif = g.s.gif;
    q.gifStart = g.exportGifStart;
    q.gifLength = g.exportGifLength;
    g.exportHasResult = false;
    auto progress = g.exportProgress;
    g.exportJob = std::async(std::launch::async, [q, progress] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ExportResult r = ExportMedia(q, progress.get());
        CoUninitialize();
        return r;
    });
}

std::string EncoderLabel(const EncoderInfo& e, uint64_t displayLuid) {
    std::string s = ToUtf8(e.friendlyName);
    if (!e.usable) return s + tr("  (declarado por el driver, no funciona en esta GPU)", "  (declared by the driver, does not work on this GPU)");
    if (e.probed && e.codec != VideoCodec::H264 && !e.tenBit) s += tr("  [solo 8 bits]", "  [8-bit only]");
    if (!e.hardware) return s + "  (software, CPU)";
    if (e.gpuIndex >= 0 && e.gpuIndex < static_cast<int>(g.hw.gpus.size())) s += "  ·  " + ToUtf8(g.hw.gpus[e.gpuIndex].name);
    s += e.adapterLuid == displayLuid ? tr("  (copia cero)", "  (zero copy)") : tr("  (copia entre GPUs)", "  (cross-GPU copy)");
    return s;
}

// ------------------------------------------------------------------ entry point

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 3 && std::wstring(argv[1]) == L"--sensor-helper") {   // elevated PawnIO reader
        const int rc = pawn::RunHelper(argc, argv);
        LocalFree(argv);
        MFShutdown();
        CoUninitialize();
        return rc;
    }
    if (argv && argc >= 5 && std::wstring(argv[1]) == L"--bench-worker") {   // benchmark child process
        CoUninitialize();
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const int rc = RunBenchWorker(argc, argv);
        LocalFree(argv);
        MFShutdown();
        CoUninitialize();
        return rc;
    }
    if (argv && argc >= 3 && std::wstring(argv[1]) == L"--selftest") {
        const int rc = RunSelfTest(argc, argv);
        LocalFree(argv);
        MFShutdown();
        CoUninitialize();
        return rc;
    }
    bool startHidden = false;
    DWORD waitPid = 0;
    for (int i = 1; argv && i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--tray") startHidden = true;
        if (a == L"--benchmark") g_benchOnStart = true;
        if (a == L"--no-welcome") g_noWelcome = true;
        if (a.rfind(L"--wait-pid=", 0) == 0) waitPid = wcstoul(a.c_str() + 11, nullptr, 10);
        for (int p = 0; p < static_cast<int>(Page::Count); ++p)
            if (a == kPageArgs[p]) g.page = static_cast<Page>(p);
    }
    if (argv) LocalFree(argv);

    // "Restart as administrator": the previous OpenREC is still closing (saving settings, finishing up).
    if (waitPid) {
        if (HANDLE prev = OpenProcess(SYNCHRONIZE, FALSE, waitPid)) {
            WaitForSingleObject(prev, 15000);
            CloseHandle(prev);
        }
    }

    // One instance: a second launch brings the first one to the front.
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\OpenRec.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(kClassName, nullptr)) PostMessageW(other, WM_COMMAND, kCmdShow, 0);
        return 0;
    }

    g.inst = hInst;
    g.s = Settings::Load();
    SetLang(g.s.ResolvedLang());
    ApplySkin();
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = MakeAppIcon(GetSystemMetrics(SM_CXICON), false, false);
    wc.hIconSm = MakeAppIcon(GetSystemMetrics(SM_CXSMICON), false, false);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    const UINT sysDpi = GetDpiForSystem();
    const int w = MulDiv(1300, sysDpi, 96), h = MulDiv(900, sysDpi, 96);
    const std::wstring title = IsElevated() ? std::wstring(L"OpenREC (") + trw(L"Administrador", L"Administrator") + L")" : L"OpenREC";
    g.hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, kClassName, title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, w, h,
                             nullptr, nullptr, hInst, nullptr);
    if (!g.hwnd) return 1;
    ApplyWindowTheme(g.hwnd);
    if (!CreateDeviceAndSwapChain(g.hwnd)) {
        MessageBoxW(nullptr, trw(L"No se pudo crear el dispositivo Direct3D 11.", L"Could not create the Direct3D 11 device."), L"OpenREC",
                    MB_ICONERROR);
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui_ImplWin32_Init(g.hwnd);
    ImGui_ImplDX11_Init(g_dev.Get(), g_ctx.Get());
    g_dpi = GetDpiForWindow(g.hwnd) / 96.0f;
    SetupUi();

    DetectHardware(g.hw);
    g.cpu = DetectCpu();
    ApplyCpuPolicy();
    g.firstRunOpen = !g.s.firstRunDone && !g_noWelcome;   // welcome + benchmark dialog
    if (g.s.pawnioAutoStart && pawn::Supported() && pawn::Installed()) pawn::Start();   // one UAC prompt
    StartProbe();
    RefreshDevices();
    RefreshWindows();
    RegisterHotkeys();
    g_bar.Create(hInst);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_tray.Create(g.hwnd);
    if (!startHidden) ShowWindow(g.hwnd, SW_SHOWDEFAULT);
    LayoutCheckInit();

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;
        Tick();
        if (!IsWindowVisible(g.hwnd) || IsIconic(g.hwnd)) {
            // Hidden in the tray or minimised: keep hotkeys, overlays and control bar alive, skip drawing.
            // Panels on screen redraw at the display's refresh rate, otherwise 20 checks a second.
            if (PanelsOnScreen()) WaitForDisplayVBlank(OverlayArea());
            else MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
            continue;
        }
        Render();
    }

    g.rec.Stop();   // finalises the MP4
    SetVulkanLayerRegistered(false);   // Vulkan games already running keep it; new ones start without it
    pawn::Stop();
    g.monitor.Stop();
    g.tel.Stop();
    if (g.shotJob.valid()) g.shotJob.wait();
    if (g.exportJob.valid()) g.exportJob.wait();
    if (g.benchJob.valid()) g.benchJob.wait();
    g.overlayWin.Destroy();
    g.inputWin.Destroy();
    if (g.inputHeld) InputMonitor::Release();
    g_bar.Destroy();
    g_tray.Destroy();
    g.s.Save();
    for (int i = 0; i < kHkCount; ++i) UnregisterHotKey(g.hwnd, kHotkeyBaseId + i);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g.hw.Release();
    g_rtv.Reset();
    g_swap.Reset();
    g_visual.Reset();
    g_dtarget.Reset();
    g_dcomp.Reset();
    g_ctx.Reset();
    g_dev.Reset();
    if (single) CloseHandle(single);
    MFShutdown();
    CoUninitialize();
    return 0;
}
