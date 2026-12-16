#include "controls.h"

#include "app.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

constexpr wchar_t kBarClass[] = L"OpenRecControlBar";
constexpr UINT_PTR kTimerId = 1;
// Logical pixels: grip + state dot + timer, then 36 px buttons 6 px apart; a 10 px gap with a
// divider separates pause / stop from the quick actions.
constexpr int kBarHeight = 48, kButtonsX = 148, kButton = 36, kGap = 6, kGroupGap = 13, kEndPad = 10;

// The panel toggles that exist both in the video and on screen get a small red "recorded" badge.
bool RecordedBadge(BarAction a) { return a == BarAction::KeysVideo || a == BarAction::MetricsVideo; }
// Toggles drawn with a slash when off (something hidden), as opposed to mute toggles (slash when on).
bool ShowToggle(BarAction a) {
    return a == BarAction::Cursor || a == BarAction::KeysVideo || a == BarAction::KeysScreen ||
           a == BarAction::MetricsVideo || a == BarAction::MetricsScreen;
}

float Smooth(float d) { return std::clamp(0.5f - d, 0.0f, 1.0f); }   // coverage of an edge at signed distance d

} // namespace

HICON MakeAppIcon(int size, bool recording, bool paused) {
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!color) return nullptr;
    auto* px = static_cast<uint32_t*>(bits);
    const float n = static_cast<float>(size);
    const float half = n * 0.5f;
    const float discR = half - 0.25f;
    const float ringR = n * 0.40f, ringW = std::max(1.0f, n * 0.075f);
    const float dotR = n * (recording ? 0.25f : 0.22f);
    float dr = 0.898f, dg = 0.282f, db = 0.302f;          // record red #E5484D
    if (paused) { dr = 0.98f; dg = 0.72f; db = 0.15f; }
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const float fx = x + 0.5f, fy = y + 0.5f;
            const float d = std::sqrt((fx - half) * (fx - half) + (fy - half) * (fy - half));
            const float aDisc = Smooth(d - discR);
            const float aRing = Smooth(std::fabs(d - ringR) - ringW * 0.5f);
            const float aDot = Smooth(d - dotR);
            float r = 0.173f, gg = 0.176f, b = 0.192f;   // graphite
            r = r * (1 - aRing) + 0.80f * aRing;
            gg = gg * (1 - aRing) + 0.81f * aRing;
            b = b * (1 - aRing) + 0.84f * aRing;
            r = r * (1 - aDot) + dr * aDot;
            gg = gg * (1 - aDot) + dg * aDot;
            b = b * (1 - aDot) + db * aDot;
            const float a = aDisc;
            px[y * size + x] = (static_cast<uint32_t>(a * 255) << 24) | (static_cast<uint32_t>(r * a * 255) << 16) |
                               (static_cast<uint32_t>(gg * a * 255) << 8) | static_cast<uint32_t>(b * a * 255);
        }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii{TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

// ------------------------------------------------------------------ control bar

bool ControlBar::Create(HINSTANCE inst) {
    if (hwnd_) return true;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kBarClass;
    RegisterClassExW(&wc);
    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kBarClass, L"OpenREC", WS_POPUP, 0, 0, 10, 10,
                            nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    if (!GetEnvironmentVariableW(L"OPENREC_CAPTURE_OWN_UI", nullptr, 0))   // diagnostics: let captures see it
        SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE);
    const DWORD round = 2;   // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd_, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round));
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

    // Tooltips: TTS_ALWAYSTIP because the bar never becomes the active window.
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    tip_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
                           WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                           CW_USEDEFAULT, hwnd_, nullptr, inst, nullptr);
    if (tip_) {
        if (!GetEnvironmentVariableW(L"OPENREC_CAPTURE_OWN_UI", nullptr, 0)) SetWindowDisplayAffinity(tip_, WDA_EXCLUDEFROMCAPTURE);
        SendMessageW(tip_, TTM_SETMAXTIPWIDTH, 0, 360);
    }
    return true;
}

void ControlBar::Destroy() {
    if (tip_) DestroyWindow(tip_);
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = tip_ = nullptr;
    tools_ = 0;
    if (font_) DeleteObject(font_);
    if (icons_) DeleteObject(icons_);
    font_ = icons_ = nullptr;
}

int ControlBar::Width() const {
    return ButtonRect(ButtonCount() - 1).right + static_cast<int>(kEndPad * dpi_);
}

void ControlBar::Layout() {
    slots_ = g.s.barActions;
    if (slots_.size() > kMaxBarActions) slots_.resize(kMaxBarActions);
    if (hover_ >= ButtonCount()) hover_ = -1;
    if (visible_) SetWindowPos(hwnd_, nullptr, 0, 0, Width(), static_cast<int>(kBarHeight * dpi_), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (!tip_) return;
    for (int i = 0; i < tools_; ++i) {
        TTTOOLINFOW ti{sizeof(ti)};
        ti.hwnd = hwnd_;
        ti.uId = static_cast<UINT_PTR>(i);
        SendMessageW(tip_, TTM_DELTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    }
    tools_ = ButtonCount();
    for (int i = 0; i < tools_; ++i) {
        TTTOOLINFOW ti{sizeof(ti)};
        ti.uFlags = TTF_SUBCLASS;
        ti.hwnd = hwnd_;
        ti.uId = static_cast<UINT_PTR>(i);
        ti.rect = ButtonRect(i);
        ti.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    }
}

std::wstring ControlBar::TipText(int i) const {
    auto withKey = [](std::wstring label, HotkeyId id) {
        const Hotkey& h = g.s.hotkeys[id];
        return h.vk ? label + L"  (" + FromUtf8(HotkeyText(h)) + L")" : label;
    };
    if (i == 0) return withKey(g.rec.IsPaused() ? trw(L"Reanudar la grabación", L"Resume recording") : trw(L"Pausar: cambia lo que necesites y reanuda", L"Pause: change what you need, then resume"), kHkPause);
    if (i == 1) return withKey(trw(L"Detener y guardar", L"Stop and save"), kHkToggle);
    if (i - 2 >= static_cast<int>(slots_.size())) return L"";
    const BarAction a = slots_[i - 2];
    std::wstring t = FromUtf8(BarActionName(a));
    const std::string st = BarActionState(a);
    if (!st.empty()) t += L": " + FromUtf8(st);
    if (a == BarAction::Mic) t = withKey(t, kHkMic);
    if (a == BarAction::Screenshot) t = withKey(t, kHkScreenshot);
    if (a == BarAction::MetricsScreen) t = withKey(t, kHkOverlay);
    if (a == BarAction::KeysScreen) t = withKey(t, kHkInputOverlay);
    if (!BarActionAvailable(a))
        t += BarActionVideoOnly(a) ? trw(L"\nNo disponible al grabar solo audio", L"\nNot available when recording audio only")
                                   : trw(L"\nNo disponible ahora", L"\nNot available right now");
    return t;
}

void ControlBar::SetVisible(bool visible) {
    if (!hwnd_ || visible == visible_) return;
    visible_ = visible;
    if (!visible) {
        KillTimer(hwnd_, kTimerId);
        ShowWindow(hwnd_, SW_HIDE);
        return;
    }
    dpi_ = GetDpiForWindow(hwnd_) / 96.0f;
    Layout();
    const int w = Width(), h = static_cast<int>(kBarHeight * dpi_);
    if (!placed_) {   // top centre of the primary work area; later the user's position is kept
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        SetWindowPos(hwnd_, HWND_TOPMOST, (wa.left + wa.right - w) / 2, wa.top + static_cast<int>(12 * dpi_), w, h, SWP_NOACTIVATE);
        placed_ = true;
    } else {
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, w, h, SWP_NOMOVE | SWP_NOACTIVATE);
    }
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    SetTimer(hwnd_, kTimerId, 250, nullptr);
}

void ControlBar::Refresh() {
    if (!hwnd_ || !visible_) return;
    if (slots_ != g.s.barActions) Layout();   // changed in Settings while recording
    InvalidateRect(hwnd_, nullptr, FALSE);
}

RECT ControlBar::ButtonRect(int i) const {
    const int b = static_cast<int>(kButton * dpi_), top = static_cast<int>((kBarHeight - kButton) / 2 * dpi_);
    int logical = kButtonsX + i * (kButton + kGap);
    if (i >= 2) logical += kGroupGap - kGap;
    const int x = static_cast<int>(logical * dpi_);
    return RECT{x, top, x + b, top + b};
}

int ControlBar::HitButton(POINT p) const {
    for (int i = 0; i < ButtonCount(); ++i) {
        RECT r = ButtonRect(i);
        if (PtInRect(&r, p)) return i;
    }
    return -1;
}

void ControlBar::Paint(HDC target) {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    HBRUSH bg = CreateSolidBrush(RGB(32, 32, 34));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    if (!font_) {
        font_ = CreateFontW(-static_cast<int>(15 * dpi_), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                            L"Segoe UI Variable Text");
        icons_ = CreateFontW(-static_cast<int>(16 * dpi_), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                             L"Segoe Fluent Icons");
    }
    SetBkMode(dc, TRANSPARENT);
    const bool paused = g.rec.IsPaused();
    // drag grip
    HBRUSH grip = CreateSolidBrush(RGB(110, 110, 115));
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 2; ++j) {
            const int gx = static_cast<int>((10 + j * 5) * dpi_), gy = static_cast<int>((16 + i * 6) * dpi_), d = static_cast<int>(2 * dpi_);
            RECT r{gx, gy, gx + d, gy + d};
            FillRect(dc, &r, grip);
        }
    DeleteObject(grip);
    // state dot
    HBRUSH dot = CreateSolidBrush(paused ? RGB(250, 184, 38) : RGB(232, 17, 35));
    HGDIOBJ oldBrush = SelectObject(dc, dot);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    const int cx = static_cast<int>(34 * dpi_), cy = rc.bottom / 2, r = static_cast<int>(6 * dpi_);
    if (!paused || (GetTickCount64() / 500) % 2) Ellipse(dc, cx - r, cy - r, cx + r + 1, cy + r + 1);
    SelectObject(dc, oldBrush);
    DeleteObject(dot);
    // timer
    const long long t = static_cast<long long>(g.rec.Stats().seconds);
    wchar_t text[32];
    swprintf(text, 32, L"%02lld:%02lld:%02lld", t / 3600, (t / 60) % 60, t % 60);
    SelectObject(dc, font_);
    SetTextColor(dc, paused ? RGB(250, 184, 38) : RGB(240, 240, 240));   // amber while paused
    RECT tr{static_cast<int>(48 * dpi_), 0, static_cast<int>(144 * dpi_), rc.bottom};
    DrawTextW(dc, text, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    // divider between pause / stop and the quick actions
    if (!slots_.empty()) {
        const int x = (ButtonRect(1).right + ButtonRect(2).left) / 2, m = static_cast<int>(12 * dpi_);
        RECT line{x, m, x + std::max(1, static_cast<int>(dpi_)), rc.bottom - m};
        HBRUSH lb = CreateSolidBrush(RGB(70, 70, 75));
        FillRect(dc, &line, lb);
        DeleteObject(lb);
    }
    // buttons: pause / resume, stop, then the quick actions
    const int rr = static_cast<int>(8 * dpi_);
    auto slash = [&](const RECT& br, COLORREF c) {
        HPEN pen = CreatePen(PS_SOLID, std::max(1, static_cast<int>(2 * dpi_)), c);
        HGDIOBJ op = SelectObject(dc, pen);
        const int m = static_cast<int>(10 * dpi_);
        MoveToEx(dc, br.left + m, br.top + m, nullptr);
        LineTo(dc, br.right - m, br.bottom - m);
        SelectObject(dc, op);
        DeleteObject(pen);
    };
    auto fillRect = [&](const RECT& r, COLORREF c, bool round) {
        HBRUSH fb = CreateSolidBrush(c);
        HGDIOBJ ob = SelectObject(dc, fb);
        if (round) RoundRect(dc, r.left, r.top, r.right, r.bottom, rr, rr);
        else Ellipse(dc, r.left, r.top, r.right, r.bottom);
        SelectObject(dc, ob);
        DeleteObject(fb);
    };
    for (int i = 0; i < ButtonCount(); ++i) {
        const RECT br = ButtonRect(i);
        const bool hot = hover_ == i;
        COLORREF fill = hot ? RGB(62, 62, 66) : RGB(45, 45, 48);
        COLORREF ink = RGB(245, 245, 245);
        wchar_t glyph[2] = {0, 0};
        bool cross = false, indicator = false, badge = false;
        if (i == 0) {
            glyph[0] = paused ? 0xE768 : 0xE769;
            if (paused) fill = hot ? RGB(200, 140, 20) : RGB(170, 118, 16);   // amber: press to resume
        } else if (i == 1) {
            glyph[0] = 0xE71A;
            fill = hot ? RGB(210, 40, 45) : RGB(185, 30, 38);
        } else {
            const BarAction a = slots_[i - 2];
            glyph[0] = BarActionGlyph(a);
            const bool on = BarActionOn(a);
            badge = RecordedBadge(a);
            if (!BarActionAvailable(a)) {
                fill = RGB(45, 45, 48);
                ink = RGB(105, 105, 110);
            } else if (a == BarAction::Mic || a == BarAction::Sound || a == BarAction::AppSound) {
                if (on) {   // muted
                    fill = hot ? RGB(120, 40, 40) : RGB(95, 32, 32);
                    cross = true;
                }
            } else if (ShowToggle(a)) {
                if (on) indicator = true;
                else { ink = RGB(150, 150, 156); cross = true; }
            } else if (a == BarAction::CursorStyle || a == BarAction::MovePanels) {
                indicator = on;
            }
        }
        fillRect(br, fill, true);
        SelectObject(dc, icons_);
        SetTextColor(dc, ink);
        RECT gr = br;
        DrawTextW(dc, glyph, 1, &gr, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        if (cross) slash(br, ink);
        if (indicator) {   // short accent line under the icon, like an active taskbar button
            const int w = static_cast<int>(12 * dpi_), h = std::max(2, static_cast<int>(3 * dpi_));
            const int cx2 = (br.left + br.right) / 2;
            RECT ir{cx2 - w / 2, br.bottom - h - static_cast<int>(2 * dpi_), cx2 + w / 2, br.bottom - static_cast<int>(2 * dpi_)};
            HBRUSH ib = CreateSolidBrush(RGB(96, 205, 255));
            FillRect(dc, &ir, ib);
            DeleteObject(ib);
        }
        if (badge) {   // red dot: this one acts on the recording itself
            const int d = static_cast<int>(7 * dpi_), m = static_cast<int>(4 * dpi_);
            fillRect(RECT{br.right - m - d, br.top + m, br.right - m, br.top + m + d}, RGB(232, 17, 35), false);
        }
    }
    SelectObject(dc, oldPen);
    BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

LRESULT CALLBACK ControlBar::Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
    auto* self = reinterpret_cast<ControlBar*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (self && self->hwnd_ == h) return self->Handle(m, w, l);
    return DefWindowProcW(h, m, w, l);
}

LRESULT ControlBar::Handle(UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_NCHITTEST: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(hwnd_, &p);
            return HitButton(p) >= 0 ? HTCLIENT : HTCAPTION;   // drag anywhere but the buttons
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_MOUSEMOVE: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            const int hv = HitButton(p);
            if (hv != hover_) { hover_ = hv; Refresh(); }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE:
            hover_ = -1;
            Refresh();
            return 0;
        case WM_LBUTTONUP: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            const int hit = HitButton(p);
            if (hit == 0) TogglePause();
            else if (hit == 1) StartOrStop();
            else if (hit >= 2 && hit - 2 < static_cast<int>(slots_.size())) RunBarAction(slots_[hit - 2]);
            if (tip_) SendMessageW(tip_, TTM_UPDATE, 0, 0);   // the tooltip shows the new state
            Refresh();
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(l);
            if (nm->hwndFrom == tip_ && nm->code == TTN_GETDISPINFOW) {
                auto* di = reinterpret_cast<NMTTDISPINFOW*>(l);
                tipBuf_ = TipText(static_cast<int>(nm->idFrom));
                di->lpszText = tipBuf_.data();
                return 0;
            }
            break;
        }
        case WM_TIMER:
            Refresh();
            return 0;
        case WM_DPICHANGED: {
            dpi_ = HIWORD(w) / 96.0f;
            if (font_) { DeleteObject(font_); DeleteObject(icons_); font_ = icons_ = nullptr; }
            const RECT* r = reinterpret_cast<const RECT*>(l);
            SetWindowPos(hwnd_, nullptr, r->left, r->top, Width(), static_cast<int>(kBarHeight * dpi_), SWP_NOZORDER | SWP_NOACTIVATE);
            Layout();   // tooltip rectangles
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd_, &ps);
            Paint(dc);
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, LOWORD(l) == HTCLIENT ? IDC_HAND : IDC_SIZEALL));
            return TRUE;
    }
    return DefWindowProcW(hwnd_, m, w, l);
}

// ------------------------------------------------------------------ tray

bool TrayIcon::Create(HWND owner) {
    owner_ = owner;
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = owner;
    nid_.uID = 1;
    nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid_.uCallbackMessage = WM_TRAYICON;
    icon_ = MakeAppIcon(GetSystemMetrics(SM_CXSMICON), false, false);
    nid_.hIcon = icon_;
    wcscpy_s(nid_.szTip, L"OpenREC");
    state_ = 0;
    return Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE;
}

void TrayIcon::Update(bool recording, bool paused) {
    const int st = recording ? (paused ? 2 : 1) : 0;
    if (st == state_ || !owner_) return;
    state_ = st;
    HICON old = icon_;
    icon_ = MakeAppIcon(GetSystemMetrics(SM_CXSMICON), recording, paused);
    nid_.hIcon = icon_;
    wcscpy_s(nid_.szTip, recording ? (paused ? trw(L"OpenREC: en pausa", L"OpenREC: paused") : trw(L"OpenREC: grabando", L"OpenREC: recording"))
                                   : L"OpenREC");
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
    if (old) DestroyIcon(old);
}

void TrayIcon::ShowMenu() {
    HMENU menu = CreatePopupMenu();
    const bool recording = g.rec.IsRecording(), paused = g.rec.IsPaused();
    auto withKey = [](const wchar_t* label, HotkeyId id) {
        const Hotkey& h = g.s.hotkeys[id];
        return h.vk ? std::wstring(label) + L"\t" + FromUtf8(HotkeyText(h)) : std::wstring(label);
    };
    auto add = [](HMENU m, UINT id, const std::wstring& text, bool checked = false, bool enabled = true, bool radio = false) {
        MENUITEMINFOW mi{sizeof(mi)};
        mi.fMask = MIIM_ID | MIIM_STRING | MIIM_STATE | MIIM_FTYPE;
        mi.fType = MFT_STRING | (radio ? MFT_RADIOCHECK : 0);
        mi.fState = (checked ? MFS_CHECKED : 0) | (enabled ? 0 : MFS_DISABLED);
        mi.wID = id;
        mi.dwTypeData = const_cast<wchar_t*>(text.c_str());
        InsertMenuItemW(m, GetMenuItemCount(m), TRUE, &mi);
    };
    auto sep = [](HMENU m) { AppendMenuW(m, MF_SEPARATOR, 0, nullptr); };
    auto submenu = [&](HMENU parent, const wchar_t* text, UINT flags = 0) {
        HMENU m = CreatePopupMenu();
        AppendMenuW(parent, MF_POPUP | flags, reinterpret_cast<UINT_PTR>(m), text);
        return m;
    };

    // status line
    {
        std::wstring st = L"OpenREC  ·  ";
        if (recording) {
            const long long t = static_cast<long long>(g.rec.Stats().seconds);
            wchar_t tm[32];
            swprintf(tm, 32, L"%02lld:%02lld:%02lld", t / 3600, (t / 60) % 60, t % 60);
            st += (paused ? trw(L"en pausa ", L"paused ") : trw(L"grabando ", L"recording ")) + std::wstring(tm);
        } else {
            st += trw(L"listo", L"ready");
        }
        add(menu, 0, st, false, false);
        sep(menu);
    }

    // recording
    add(menu, kCmdToggle, withKey(recording ? trw(L"Detener y guardar", L"Stop and save") : trw(L"Iniciar grabación", L"Start recording"), kHkToggle),
        false, recording || !Probing());
    add(menu, kCmdPause, withKey(paused ? trw(L"Reanudar", L"Resume") : trw(L"Pausar", L"Pause"), kHkPause), false, recording);
    add(menu, kCmdShot, withKey(trw(L"Captura de pantalla", L"Screenshot"), kHkScreenshot));
    sep(menu);

    // what to record (locked while recording)
    {
        HMENU m = submenu(menu, trw(L"Qué grabar", L"What to record"));
        const RecordKind kinds[] = {RecordKind::Video, RecordKind::VideoOnly, RecordKind::AudioOnly};
        const wchar_t* names[] = {trw(L"Vídeo con audio", L"Video with audio"), trw(L"Solo vídeo", L"Video only"), trw(L"Solo audio", L"Audio only")};
        for (int i = 0; i < 3; ++i)
            add(m, kCmdKindBase + static_cast<UINT>(kinds[i]), names[i], g.s.recordKind == kinds[i], !recording, true);
        sep(m);
        for (size_t i = 0; i < g.displays.size() && i < 16; ++i) {
            const auto& d = g.displays[i];
            std::wstring name = d.name.size() > 4 ? d.name.substr(4) : d.name;   // "\\.\DISPLAY1" -> "DISPLAY1"
            name += L"   " + std::to_wstring(d.width) + L"×" + std::to_wstring(d.height) + L" @ " + std::to_wstring(d.refreshHz) + L" Hz";
            add(m, kCmdDisplayBase + static_cast<UINT>(i), trw(L"Pantalla: ", L"Display: ") + name,
                g.s.captureMode == CaptureMode::Display && g.s.monitorIndex == i, !recording && HasVideo(g.s.recordKind), true);
        }
        if (!g.s.windowExe.empty()) {
            const std::wstring w = g.s.windowTitle.empty() ? g.s.windowExe : g.s.windowTitle;
            add(m, kCmdWindowSource, trw(L"Ventana: ", L"Window: ") + (w.size() > 48 ? w.substr(0, 47) + L"…" : w),
                g.s.captureMode == CaptureMode::Window, !recording && HasVideo(g.s.recordKind), true);
        }
    }
    // audio
    {
        HMENU m = submenu(menu, trw(L"Audio", L"Audio"), HasAudio(g.s.recordKind) ? 0 : MF_GRAYED);
        add(m, kCmdMic, withKey(trw(L"Silenciar micrófonos", L"Mute microphones"), kHkMic), BarActionOn(BarAction::Mic), BarActionAvailable(BarAction::Mic));
        add(m, kCmdSound, trw(L"Silenciar sonido del equipo", L"Mute computer sound"), BarActionOn(BarAction::Sound), BarActionAvailable(BarAction::Sound));
        add(m, kCmdAppSound, trw(L"Silenciar la app capturada", L"Mute the captured app"), BarActionOn(BarAction::AppSound), BarActionAvailable(BarAction::AppSound));
    }
    // pointer
    {
        HMENU m = submenu(menu, trw(L"Puntero", L"Pointer"), HasVideo(g.s.recordKind) ? 0 : MF_GRAYED);
        const wchar_t* modes[] = {trw(L"Mostrar", L"Show"), trw(L"Ocultar", L"Hide"), trw(L"Resaltar + clics", L"Highlight + clicks"), trw(L"Solo clics", L"Clicks only")};
        for (int i = 0; i < 4; ++i) add(m, kCmdCursorBase + i, modes[i], static_cast<int>(g.s.cursor) == i, true, true);
        sep(m);
        const bool clicks = g.s.cursor == CursorMode::Highlight || g.s.cursor == CursorMode::ClicksOnly;
        const wchar_t* fx[] = {trw(L"Efecto: anillos", L"Effect: rings"), trw(L"Efecto: toque", L"Effect: touch"), trw(L"Efecto: gota de agua", L"Effect: water drop")};
        for (int i = 0; i < 3; ++i) add(m, kCmdEffectBase + i, fx[i], static_cast<int>(g.s.clickEffect) == i, clicks, true);
    }
    // overlays
    {
        HMENU m = submenu(menu, trw(L"Overlays", L"Overlays"));
        add(m, kCmdMetricsVideo, trw(L"Métricas en el vídeo", L"Metrics in the video"), g.s.overlayVideo, HasVideo(g.s.recordKind));
        add(m, kCmdMetricsScreen, withKey(trw(L"Métricas en pantalla", L"Metrics on screen"), kHkOverlay), g.s.overlayScreen);
        sep(m);
        add(m, kCmdKeysVideo, trw(L"Teclas y ratón en el vídeo", L"Keys and mouse in the video"), g.s.input.video, HasVideo(g.s.recordKind));
        add(m, kCmdKeysScreen, withKey(trw(L"Teclas y ratón en pantalla", L"Keys and mouse on screen"), kHkInputOverlay), g.s.input.screen);
        sep(m);
        add(m, kCmdMovePanels, trw(L"Mover paneles", L"Move panels"), g.editPanels, BarActionAvailable(BarAction::MovePanels));
    }
    sep(menu);

    // files
    add(menu, kCmdOpenFolder, trw(L"Abrir carpeta de grabaciones", L"Open recordings folder"));
    {
        const std::wstring last = g.rec.CurrentFile();
        const bool have = !last.empty() && GetFileAttributesW(last.c_str()) != INVALID_FILE_ATTRIBUTES;
        add(menu, kCmdShowLast, trw(L"Mostrar la última grabación", L"Show the last recording"), false, have);
    }
    sep(menu);

    // behaviour
    {
        HMENU m = submenu(menu, trw(L"Opciones", L"Options"));
        add(m, kCmdControlBar, trw(L"Barra flotante al grabar", L"Floating bar while recording"), g.s.controlBar);
        add(m, kCmdCloseToTray, trw(L"Cerrar la ventana la envía a la bandeja", L"Closing the window sends it to the tray"), g.s.closeToTray);
        add(m, kCmdMinimizeToTray, trw(L"Minimizar la envía a la bandeja", L"Minimising sends it to the tray"), g.s.minimizeToTray);
        add(m, kCmdStartup, trw(L"Iniciar con Windows (en la bandeja)", L"Start with Windows (in the tray)"), StartWithWindows());
        sep(m);
        add(m, kCmdSettings, trw(L"Todos los ajustes…", L"All settings…"));
    }
    add(menu, kCmdShow, trw(L"Abrir OpenREC", L"Open OpenREC"));
    add(menu, kCmdExit, recording ? trw(L"Salir (guarda la grabación)", L"Exit (saves the recording)") : trw(L"Salir", L"Exit"));
    SetMenuDefaultItem(menu, kCmdShow, FALSE);   // submenus are destroyed with the menu (DestroyMenu is recursive)

    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(owner_);   // so the menu closes when clicking elsewhere
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, p.x, p.y, 0, owner_, nullptr);
    PostMessageW(owner_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void TrayIcon::Notify(const wchar_t* title, const wchar_t* text) {
    if (!owner_) return;
    NOTIFYICONDATAW n = nid_;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON | NIIF_RESPECT_QUIET_TIME;
    n.hBalloonIcon = icon_;
    wcsncpy_s(n.szInfoTitle, title, _TRUNCATE);
    wcsncpy_s(n.szInfo, text, _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

void TrayIcon::Destroy() {
    if (owner_) Shell_NotifyIconW(NIM_DELETE, &nid_);
    owner_ = nullptr;
    if (icon_) DestroyIcon(icon_);
    icon_ = nullptr;
}
