// Recording controls outside the main window:
//   ControlBar: small floating bar (timer, pause, stop, then the quick actions chosen in
//               Settings::barActions), draggable, rounded Windows 11 corners, with tooltips;
//               excluded from every capture so it never shows in the video.
//   TrayIcon:   notification-area icon with a menu; the icon turns red while recording.
#pragma once

#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>

#include "config.h"

constexpr UINT WM_TRAYICON = WM_APP + 1;
enum TrayCommand : UINT {
    kCmdToggle = 100, kCmdPause, kCmdShow, kCmdExit, kCmdMic, kCmdShot,
    kCmdSound, kCmdAppSound, kCmdControlBar, kCmdOpenFolder, kCmdShowLast, kCmdSettings, kCmdStartup, kCmdMinimizeToTray, kCmdCloseToTray,
    kCmdMetricsScreen, kCmdMetricsVideo, kCmdKeysScreen, kCmdKeysVideo, kCmdMovePanels,
    kCmdKindBase = 200,      // + RecordKind
    kCmdCursorBase = 210,    // + CursorMode
    kCmdEffectBase = 220,    // + ClickEffect
    kCmdWindowSource = 230,  // capture the remembered window
    kCmdDisplayBase = 240,   // + display index (up to 16)
};

// Generated at runtime: the round REC logo (graphite disc, light ring, red dot; amber when paused,
// larger dot while recording).
HICON MakeAppIcon(int size, bool recording, bool paused);

class ControlBar {
public:
    bool Create(HINSTANCE inst);
    void Destroy();
    void SetVisible(bool visible);
    bool Visible() const { return visible_; }
    HWND Hwnd() const { return hwnd_; }
    void Refresh();   // repaint (timer, states); picks up a changed list of quick actions

private:
    static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l);
    LRESULT Handle(UINT m, WPARAM w, LPARAM l);
    int ButtonCount() const { return 2 + static_cast<int>(slots_.size()); }
    int HitButton(POINT client) const;   // -1 none, 0 pause, 1 stop, 2.. quick action slots_[i - 2]
    void Paint(HDC dc);
    RECT ButtonRect(int i) const;
    int Width() const;                   // physical pixels
    void Layout();                       // size the window and the tooltips for slots_
    std::wstring TipText(int button) const;

    HWND hwnd_ = nullptr, tip_ = nullptr;
    bool visible_ = false;
    bool placed_ = false;
    int hover_ = -1;
    float dpi_ = 1.0f;
    HFONT font_ = nullptr, icons_ = nullptr;
    std::vector<BarAction> slots_;
    int tools_ = 0;                      // tooltip tools registered
    std::wstring tipBuf_;
};

class TrayIcon {
public:
    bool Create(HWND owner);
    void Update(bool recording, bool paused);
    void ShowMenu();
    void Notify(const wchar_t* title, const wchar_t* text);   // a notification from the tray icon
    void Destroy();

private:
    NOTIFYICONDATAW nid_{};
    HWND owner_ = nullptr;
    HICON icon_ = nullptr;
    int state_ = -1;
};
