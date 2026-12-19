#include "input.h"

#include "i18n.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

using Microsoft::WRL::ComPtr;

int64_t InputNowMs() { return static_cast<int64_t>(GetTickCount64()); }

namespace {

std::mutex g_mutex;
std::thread g_thread;
DWORD g_threadId = 0;
int g_refs = 0;
std::atomic<bool> g_active{false};

// state (g_mutex)
std::deque<KeyChord> g_chords;
std::set<UINT> g_held;              // non-modifier keys down
bool g_mods[4] = {};                // Ctrl, Shift, Alt, Win
std::atomic<bool> g_synthetic{false};   // test events were injected (selftest)
bool g_modAlone[4] = {};            // modifier pressed with nothing else (yet)
bool g_buttons[5] = {};
int64_t g_buttonTime[5] = {};
int g_wheel = 0;
int64_t g_wheelTime = 0;
std::deque<ClickMark> g_clicks;

int ModIndex(UINT vk) {
    switch (vk) {
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return 0;
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return 1;
        case VK_MENU: case VK_LMENU: case VK_RMENU: return 2;
        case VK_LWIN: case VK_RWIN: return 3;
        default: return -1;
    }
}

const wchar_t* ModName(int i) {
    switch (i) {
        case 0: return L"Ctrl";
        case 1: return trw(L"Mayús", L"Shift");
        case 2: return L"Alt";
        default: return L"Win";
    }
}

std::wstring KeyName(UINT vk) {
    switch (vk) {
        case VK_RETURN: return trw(L"Intro", L"Enter");
        case VK_SPACE: return trw(L"Espacio", L"Space");
        case VK_BACK: return trw(L"Retroceso", L"Backspace");
        case VK_DELETE: return trw(L"Supr", L"Del");
        case VK_TAB: return L"Tab";
        case VK_ESCAPE: return L"Esc";
        case VK_CAPITAL: return trw(L"Bloq Mayús", L"Caps Lock");
        case VK_LEFT: return L"←";
        case VK_RIGHT: return L"→";
        case VK_UP: return L"↑";
        case VK_DOWN: return L"↓";
        case VK_HOME: return trw(L"Inicio", L"Home");
        case VK_END: return trw(L"Fin", L"End");
        case VK_PRIOR: return trw(L"RePág", L"PgUp");
        case VK_NEXT: return trw(L"AvPág", L"PgDn");
        case VK_INSERT: return trw(L"Insert", L"Ins");
        case VK_SNAPSHOT: return trw(L"Impr Pant", L"PrtSc");
        case VK_PAUSE: return trw(L"Pausa", L"Pause");
        case VK_APPS: return trw(L"Menú", L"Menu");
        case VK_NUMLOCK: return trw(L"Bloq Num", L"Num Lock");
        case VK_SCROLL: return trw(L"Bloq Despl", L"Scroll Lock");
        case VK_VOLUME_MUTE: return trw(L"Silencio", L"Mute");
        case VK_VOLUME_UP: return L"Vol +";
        case VK_VOLUME_DOWN: return L"Vol −";
        case VK_MEDIA_PLAY_PAUSE: return L"⏯";
        case VK_MEDIA_NEXT_TRACK: return L"⏭";
        case VK_MEDIA_PREV_TRACK: return L"⏮";
        case VK_ADD: return L"Num +";
        case VK_SUBTRACT: return L"Num −";
        case VK_MULTIPLY: return L"Num *";
        case VK_DIVIDE: return L"Num /";
        case VK_DECIMAL: return L"Num .";
        default: break;
    }
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return L"Num " + std::to_wstring(vk - VK_NUMPAD0);
    const UINT ch = MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7FFFFFFF;
    if (ch >= 0x20) return std::wstring(1, static_cast<wchar_t>(towupper(static_cast<wint_t>(ch))));
    return L"vk" + std::to_wstring(vk);
}

// Character typed by a plain key press (no Ctrl/Alt/Win), or 0.
wchar_t TypedChar(UINT vk, bool shift) {
    if (vk == VK_SPACE) return L' ';
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return static_cast<wchar_t>(L'0' + (vk - VK_NUMPAD0));
    const UINT ch = MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR);
    if (ch & 0x80000000) return 0;   // dead key (accents)
    if (ch < 0x20) return 0;
    wchar_t c = static_cast<wchar_t>(ch);
    const bool caps = (GetKeyState(VK_CAPITAL) & 1) != 0;
    if (iswalpha(c)) c = (shift != caps) ? static_cast<wchar_t>(towupper(c)) : static_cast<wchar_t>(towlower(c));
    return c;
}

void PushChord(KeyChord c) {
    const int64_t now = c.timeMs;
    if (!g_chords.empty()) {
        KeyChord& last = g_chords.back();
        if (!last.text && !c.text && last.keys == c.keys && now - last.timeMs < 1500) {
            ++last.count;
            last.timeMs = now;
            last.held = c.held;
            return;
        }
    }
    g_chords.push_back(std::move(c));
    while (g_chords.size() > 8) g_chords.pop_front();
}

std::vector<std::wstring> HeldMods() {
    std::vector<std::wstring> m;
    for (int i = 0; i < 4; ++i)
        if (g_mods[i]) m.push_back(ModName(i));
    return m;
}

void OnKey(UINT vk, bool down) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const int64_t now = InputNowMs();
    const int mi = ModIndex(vk);
    if (mi >= 0) {
        if (down) {
            if (!g_mods[mi]) g_modAlone[mi] = true;
            g_mods[mi] = true;
        } else {
            g_mods[mi] = false;
            if (g_modAlone[mi] && mi != 1) {   // Ctrl / Alt / Win pressed alone (Shift alone is just typing)
                KeyChord c;
                c.keys = {ModName(mi)};
                c.timeMs = now;
                PushChord(c);
            }
            g_modAlone[mi] = false;
        }
        return;
    }
    if (!down) {
        g_held.erase(vk);
        for (auto& c : g_chords) c.held = false;
        return;
    }
    const bool repeat = g_held.count(vk) != 0;
    g_held.insert(vk);
    for (bool& a : g_modAlone) a = false;
    const bool combo = g_mods[0] || g_mods[2] || g_mods[3];
    if (!combo) {
        const wchar_t ch = TypedChar(vk, g_mods[1]);
        if (ch) {   // plain typing: merge into one cap
            if (!g_chords.empty() && g_chords.back().text && now - g_chords.back().timeMs < 1500) {
                std::wstring& s = g_chords.back().keys[0];
                s += ch;
                if (s.size() > 18) s.erase(0, s.size() - 18);
                g_chords.back().timeMs = now;
                g_chords.back().held = true;
            } else {
                KeyChord c;
                c.keys = {std::wstring(1, ch)};
                c.text = true;
                c.timeMs = now;
                c.held = true;
                PushChord(c);
            }
            return;
        }
    }
    if (repeat && !g_chords.empty()) {   // auto-repeat of a held key
        g_chords.back().timeMs = now;
        return;
    }
    KeyChord c;
    c.keys = HeldMods();
    c.keys.push_back(KeyName(vk));
    c.timeMs = now;
    c.held = true;
    PushChord(c);
}

const wchar_t* ButtonName(int b) {
    switch (b) {
        case 0: return trw(L"Clic izq.", L"Left click");
        case 1: return trw(L"Clic der.", L"Right click");
        case 2: return trw(L"Clic central", L"Middle click");
        case 3: return trw(L"Botón 4", L"Button 4");
        default: return trw(L"Botón 5", L"Button 5");
    }
}

void OnButton(int b, bool down, POINT pt) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const int64_t now = InputNowMs();
    g_buttons[b] = down;
    if (!down) return;
    g_buttonTime[b] = now;
    g_clicks.push_back({b, pt, now});
    while (!g_clicks.empty() && g_clicks.front().timeMs < now - 1000) g_clicks.pop_front();
    for (bool& a : g_modAlone) a = false;
    if (g_mods[0] || g_mods[1] || g_mods[2] || g_mods[3]) {   // Ctrl+click etc. is a shortcut too
        KeyChord c;
        c.keys = HeldMods();
        c.keys.push_back(ButtonName(b));
        c.timeMs = now;
        PushChord(c);
    }
}

void OnWheel(int dir) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_wheel = dir;
    g_wheelTime = InputNowMs();
}

LRESULT CALLBACK KeyboardProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) {
        const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(l);
        const bool down = w == WM_KEYDOWN || w == WM_SYSKEYDOWN;
        OnKey(k->vkCode, down);
    }
    return CallNextHookEx(nullptr, code, w, l);
}

LRESULT CALLBACK MouseProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) {
        const auto* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(l);
        switch (w) {
            case WM_LBUTTONDOWN: OnButton(0, true, m->pt); break;
            case WM_LBUTTONUP: OnButton(0, false, m->pt); break;
            case WM_RBUTTONDOWN: OnButton(1, true, m->pt); break;
            case WM_RBUTTONUP: OnButton(1, false, m->pt); break;
            case WM_MBUTTONDOWN: OnButton(2, true, m->pt); break;
            case WM_MBUTTONUP: OnButton(2, false, m->pt); break;
            case WM_XBUTTONDOWN: OnButton(HIWORD(m->mouseData) == XBUTTON1 ? 3 : 4, true, m->pt); break;
            case WM_XBUTTONUP: OnButton(HIWORD(m->mouseData) == XBUTTON1 ? 3 : 4, false, m->pt); break;
            case WM_MOUSEWHEEL: OnWheel(static_cast<short>(HIWORD(m->mouseData)) > 0 ? 1 : -1); break;
            case WM_MOUSEHWHEEL: OnWheel(static_cast<short>(HIWORD(m->mouseData)) > 0 ? 2 : -2); break;
            default: break;
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

void HookThread(HANDLE ready) {
    MSG msg;
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);   // create the queue before signalling
    HHOOK kb = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, GetModuleHandleW(nullptr), 0);
    HHOOK ms = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
    SetEvent(ready);
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    if (kb) UnhookWindowsHookEx(kb);
    if (ms) UnhookWindowsHookEx(ms);
}

} // namespace

void InputMonitor::Acquire() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_refs++ > 0) return;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = std::thread([ready] {
        g_threadId = GetCurrentThreadId();
        HookThread(ready);
    });
    // the hook thread only needs g_mutex inside the hook procedures, which run after `ready`
    g_mutex.unlock();
    WaitForSingleObject(ready, 2000);
    g_mutex.lock();
    CloseHandle(ready);
    g_active = true;
}

void InputMonitor::Release() {
    std::thread t;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_refs == 0 || --g_refs > 0) return;
        PostThreadMessageW(g_threadId, WM_QUIT, 0, 0);
        t = std::move(g_thread);
        g_active = false;
    }
    if (t.joinable()) t.join();
    std::lock_guard<std::mutex> lock(g_mutex);
    g_chords.clear();
    g_held.clear();
    g_clicks.clear();
    for (bool& m : g_mods) m = false;
    for (bool& b : g_buttons) b = false;
}

bool InputMonitor::Active() { return g_active; }

InputSnapshot InputMonitor::Snapshot(bool combosOnly, uint32_t keepMs) {
    std::lock_guard<std::mutex> lock(g_mutex);
    InputSnapshot s;
    s.nowMs = InputNowMs();
    // a missed key-up (secure desktop, UAC prompt) must not leave a key "held" forever
    // (not with test events: those never reach the system keyboard state)
    const UINT modVk[4] = {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN};
    for (int i = 0; i < 4 && !g_synthetic; ++i)
        if (g_mods[i] && !(GetAsyncKeyState(modVk[i]) & 0x8000) && !(i == 3 && (GetAsyncKeyState(VK_RWIN) & 0x8000)) && g_threadId)
            g_mods[i] = false;
    for (const auto& c : g_chords) {
        if (!c.held && c.timeMs < s.nowMs - static_cast<int64_t>(keepMs)) continue;
        if (combosOnly) {
            bool mod = false;
            for (const auto& k : c.keys) mod |= k == L"Ctrl" || k == L"Alt" || k == L"Win";
            if (!mod || c.text) continue;
        }
        s.chords.push_back(c);
    }
    s.heldModifiers = HeldMods();
    for (int i = 0; i < 5; ++i) {
        s.buttons[i] = g_buttons[i];
        s.buttonTime[i] = g_buttonTime[i];
    }
    s.wheel = g_wheel;
    s.wheelTime = g_wheelTime;
    for (const auto& c : g_clicks)
        if (c.timeMs >= s.nowMs - 1000) s.clicks.push_back(c);
    return s;
}

void InputMonitor::InjectKey(UINT vk, bool down) {
    g_synthetic = true;
    OnKey(vk, down);
}
void InputMonitor::InjectButton(int button, bool down, POINT pt) { OnButton(button, down, pt); }
void InputMonitor::InjectWheel(int dir) { OnWheel(dir); }

// ---------------------------------------------------------------- painting

namespace {
constexpr uint32_t kPressed = 0xE5484D;   // OpenRec red
}

D2D1_SIZE_F PaintInputPanel(ID2D1RenderTarget* rt, D2D1_POINT_2F o, TextKit& text, const InputSnapshot& in,
                            const InputOverlayConfig& cfg, const OverlayConfig& look, float k, float boost) {
    text.Ensure(look.font, k * look.fontSize / 100.0f);
    const float fk = k * look.fontSize / 100.0f;
    const float pad = 12 * k, gap = 10 * k, capH = 30 * fk, capPad = 10 * fk, lineGap = 6 * k;
    const int64_t now = in.nowMs;
    const float fade = static_cast<float>(cfg.fadeMs);

    // what is visible
    const bool wheelRecent = now - in.wheelTime < 450;
    bool anyButton = false;
    for (int i = 0; i < 5; ++i) anyButton |= in.buttons[i] || now - in.buttonTime[i] < 300;
    const bool showMouse = cfg.mouse && (anyButton || (cfg.scroll && wheelRecent) || !in.chords.empty());
    std::vector<const KeyChord*> lines;
    if (cfg.keys) {
        const size_t first = in.chords.size() > 3 ? in.chords.size() - 3 : 0;
        for (size_t i = first; i < in.chords.size(); ++i) lines.push_back(&in.chords[i]);
    }
    std::vector<std::wstring> live;   // modifiers held right now, shown as a chord being formed
    if (cfg.keys && !cfg.combosOnly && !in.heldModifiers.empty() && (lines.empty() || !lines.back()->held)) live = in.heldModifiers;
    if (cfg.keys && cfg.combosOnly && !in.heldModifiers.empty() && (lines.empty() || !lines.back()->held)) {
        for (const auto& m : in.heldModifiers)
            if (m == L"Ctrl" || m == L"Alt" || m == L"Win") { live = in.heldModifiers; break; }
    }
    if (!showMouse && lines.empty() && live.empty()) return D2D1::SizeF(0, 0);

    // measure the chord lines
    auto capWidth = [&](const std::wstring& s) { return std::max(capH, text.TextWidth(TextKit::Body, s) + 2 * capPad); };
    const float plusW = text.TextWidth(TextKit::Caption, L"+") + 8 * k;
    auto lineWidth = [&](const std::vector<std::wstring>& keys, int count) {
        float w = 0;
        for (size_t i = 0; i < keys.size(); ++i) w += capWidth(keys[i]) + (i ? plusW : 0);
        if (count > 1) w += 6 * k + text.TextWidth(TextKit::Caption, L"×" + std::to_wstring(count));
        return w;
    };
    float keysW = 0;
    for (auto* c : lines) keysW = std::max(keysW, lineWidth(c->keys, c->count));
    if (!live.empty()) keysW = std::max(keysW, lineWidth(live, 1));
    const size_t nLines = lines.size() + (live.empty() ? 0 : 1);
    const float keysH = nLines ? nLines * capH + (nLines - 1) * lineGap : 0;
    const float mouseW = showMouse ? 32 * k : 0, mouseH = showMouse ? 48 * k : 0;
    const float W = pad * 2 + mouseW + (showMouse && nLines ? gap : 0) + keysW;
    const float Hh = pad * 2 + std::max(mouseH, keysH);
    if (!rt) return D2D1::SizeF(std::ceil(W), std::ceil(Hh));

    OverlayConfig bgLook = look;
    PaintPanelBackground(rt, D2D1::RectF(o.x, o.y, o.x + W, o.y + Hh), bgLook, k, boost);
    ComPtr<ID2D1SolidColorBrush> txt, lbl, capFill, capLine, pressed, pressedFill;
    rt->CreateSolidColorBrush(Rgb(look.text, 1, boost), &txt);
    rt->CreateSolidColorBrush(Rgb(look.label, 1, boost), &lbl);
    rt->CreateSolidColorBrush(Rgb(look.text, 0.10f, boost), &capFill);
    rt->CreateSolidColorBrush(Rgb(look.text, 0.22f, boost), &capLine);
    rt->CreateSolidColorBrush(Rgb(kPressed, 1, boost), &pressed);
    rt->CreateSolidColorBrush(Rgb(kPressed, 0.85f, boost), &pressedFill);

    // mouse
    if (showMouse) {
        const float mx = o.x + pad, my = o.y + pad + (Hh - 2 * pad - mouseH) / 2;
        const D2D1_RECT_F body = D2D1::RectF(mx, my, mx + mouseW, my + mouseH);
        const float r = mouseW / 2;
        const float split = my + mouseH * 0.42f, midX = mx + mouseW / 2;
        auto pressedAlpha = [&](int b) {
            if (in.buttons[b]) return 1.0f;
            const float age = static_cast<float>(now - in.buttonTime[b]);
            return age < 300 ? 1.0f - age / 300.0f : 0.0f;
        };
        ComPtr<ID2D1Factory> fac;
        rt->GetFactory(&fac);
        auto halfFill = [&](bool left, float a) {   // top half of one side, clipped by the body shape
            if (a <= 0 || !fac) return;
            ComPtr<ID2D1RoundedRectangleGeometry> shape;
            fac->CreateRoundedRectangleGeometry(D2D1::RoundedRect(body, r, r), &shape);
            ComPtr<ID2D1RectangleGeometry> side;
            fac->CreateRectangleGeometry(left ? D2D1::RectF(mx, my, midX, split) : D2D1::RectF(midX, my, mx + mouseW, split), &side);
            ComPtr<ID2D1PathGeometry> both;
            ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(fac->CreatePathGeometry(&both)) || FAILED(both->Open(&sink))) return;
            shape->CombineWithGeometry(side.Get(), D2D1_COMBINE_MODE_INTERSECT, nullptr, sink.Get());
            sink->Close();
            pressedFill->SetOpacity(a);
            rt->FillGeometry(both.Get(), pressedFill.Get());
            pressedFill->SetOpacity(1);
        };
        rt->FillRoundedRectangle(D2D1::RoundedRect(body, r, r), capFill.Get());
        halfFill(true, pressedAlpha(0));
        halfFill(false, pressedAlpha(1));
        rt->DrawRoundedRectangle(D2D1::RoundedRect(body, r, r), capLine.Get(), 1.5f * k);
        rt->DrawLine(D2D1::Point2F(mx, split), D2D1::Point2F(mx + mouseW, split), capLine.Get(), 1.2f * k);
        rt->DrawLine(D2D1::Point2F(midX, my), D2D1::Point2F(midX, split), capLine.Get(), 1.2f * k);
        // wheel
        const D2D1_RECT_F wheel = D2D1::RectF(midX - 3 * k, my + 7 * k, midX + 3 * k, my + 19 * k);
        const bool wheelOn = (cfg.scroll && wheelRecent) || pressedAlpha(2) > 0;
        rt->FillRoundedRectangle(D2D1::RoundedRect(wheel, 3 * k, 3 * k), wheelOn ? pressed.Get() : capLine.Get());
        if (cfg.scroll && wheelRecent && (in.wheel == 1 || in.wheel == -1)) {   // arrow next to the mouse
            const float ax = mx + mouseW + 5 * k, ay = in.wheel > 0 ? my + 4 * k : my + 22 * k;
            const float dir = in.wheel > 0 ? -1.0f : 1.0f;
            ComPtr<ID2D1PathGeometry> tri;
            ComPtr<ID2D1GeometrySink> sink;
            if (fac && SUCCEEDED(fac->CreatePathGeometry(&tri)) && SUCCEEDED(tri->Open(&sink))) {
                const float cy = ay + 6 * k;
                sink->BeginFigure(D2D1::Point2F(ax, cy - dir * 5 * k), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(ax + 9 * k, cy - dir * 5 * k));
                sink->AddLine(D2D1::Point2F(ax + 4.5f * k, cy + dir * 4 * k));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                rt->FillGeometry(tri.Get(), pressed.Get());
            }
        }
    }

    // chords: newest at the bottom, older ones fade out
    float y = o.y + pad + (Hh - 2 * pad - keysH) / 2;
    const float kx = o.x + pad + mouseW + (showMouse ? gap : 0);
    auto drawLine = [&](const std::vector<std::wstring>& keys, int count, bool held, float alpha) {
        float x = kx;
        txt->SetOpacity(alpha);
        lbl->SetOpacity(alpha);
        capFill->SetOpacity(alpha);
        capLine->SetOpacity(alpha);
        for (size_t i = 0; i < keys.size(); ++i) {
            if (i) {
                if (auto* f = text.Get(TextKit::Caption)) {
                    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                    rt->DrawText(L"+", 1, f, D2D1::RectF(x, y, x + plusW, y + capH), lbl.Get());
                }
                x += plusW;
            }
            const float cw = capWidth(keys[i]);
            const D2D1_ROUNDED_RECT cap = D2D1::RoundedRect(D2D1::RectF(x, y, x + cw, y + capH), 6 * k, 6 * k);
            rt->FillRoundedRectangle(cap, capFill.Get());
            rt->DrawRoundedRectangle(cap, held ? pressed.Get() : capLine.Get(), (held ? 1.6f : 1.0f) * k);
            // key-cap bottom edge
            rt->DrawLine(D2D1::Point2F(x + 6 * k, y + capH - 1 * k), D2D1::Point2F(x + cw - 6 * k, y + capH - 1 * k), capLine.Get(), 1.5f * k);
            if (auto* f = text.Get(TextKit::Body)) {
                f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                rt->DrawText(keys[i].c_str(), static_cast<UINT32>(keys[i].size()), f, D2D1::RectF(x, y, x + cw, y + capH - 1 * k), txt.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            x += cw;
        }
        if (count > 1) {
            const std::wstring n = L"×" + std::to_wstring(count);
            if (auto* f = text.Get(TextKit::Caption)) {
                f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
                rt->DrawText(n.c_str(), static_cast<UINT32>(n.size()), f, D2D1::RectF(x + 6 * k, y, x + 200 * k, y + capH), lbl.Get());
            }
        }
        txt->SetOpacity(1);
        lbl->SetOpacity(1);
        capFill->SetOpacity(1);
        capLine->SetOpacity(1);
        y += capH + lineGap;
    };
    for (auto* c : lines) {
        const float age = static_cast<float>(now - c->timeMs);
        const float alpha = c->held ? 1.0f : std::clamp(1.0f - (age - fade * 0.6f) / (fade * 0.4f), 0.0f, 1.0f);
        drawLine(c->keys, c->count, c->held, std::max(alpha, 0.05f));
    }
    if (!live.empty()) drawLine(live, 1, true, 1.0f);
    return D2D1::SizeF(std::ceil(W), std::ceil(Hh));
}

void DrawInputPanel(FrameDecorator& dec, TextKit& text, const InputSnapshot& in, const InputOverlayConfig& cfg, const OverlayConfig& look) {
    ID2D1DeviceContext* ctx = dec.Ctx();
    if (!ctx) return;
    const float k = std::max(0.6f, dec.Height() / 1080.0f) * cfg.scale / 100.0f;
    const D2D1_SIZE_F sz = PaintInputPanel(nullptr, D2D1::Point2F(0, 0), text, in, cfg, look, k, dec.Boost());
    if (sz.width <= 0) return;
    const SIZE size{static_cast<LONG>(sz.width), static_cast<LONG>(sz.height)};
    const POINT p = PlacePanel(cfg.place, RECT{0, 0, static_cast<LONG>(dec.Width()), static_cast<LONG>(dec.Height())}, size,
                               static_cast<int>(24 * k));
    const D2D1_RECT_F r = D2D1::RectF((float)p.x, (float)p.y, (float)(p.x + size.cx), (float)(p.y + size.cy));
    if (look.blur && look.opacity < 100) dec.BlurBehind(r, look.blur * k * 0.6f, look.radius * k);
    PaintInputPanel(ctx, D2D1::Point2F(r.left, r.top), text, in, cfg, look, k, dec.Boost());
}

bool InputOverlayWindow::Create(HINSTANCE inst, std::wstring& error) {
    if (panel_.Hwnd()) return true;
    if (!text_.Init(error)) return false;
    return panel_.Create(inst, L"OpenREC keys", error);
}

void InputOverlayWindow::Show(const InputSnapshot& in, RECT area, const InputOverlayConfig& cfg, const OverlayConfig& look) {
    if (!panel_.Hwnd()) return;
    const float k = std::max(0.8f, (area.bottom - area.top) / 1080.0f) * cfg.scale / 100.0f;
    InputSnapshot shown = in;
    if (panel_.Editable() && shown.chords.empty()) {   // something to grab while positioning it
        KeyChord demo;
        demo.keys = {L"Ctrl", trw(L"Mayús", L"Shift"), L"S"};
        demo.timeMs = in.nowMs;
        shown.chords.push_back(demo);
    }
    const D2D1_SIZE_F sz = PaintInputPanel(nullptr, D2D1::Point2F(0, 0), text_, shown, cfg, look, k, 1.0f);
    if (sz.width <= 0) {
        panel_.Hide();
        return;
    }
    const SIZE size{static_cast<LONG>(sz.width), static_cast<LONG>(sz.height)};
    lastSize_ = size;
    const POINT pos = PlacePanel(cfg.place, area, size, static_cast<int>(24 * k));
    panel_.Present(pos.x, pos.y, size.cx, size.cy, look.blur > 0 && look.opacity < 100, look.radius * k,
                   [&](ID2D1RenderTarget* rt) { PaintInputPanel(rt, D2D1::Point2F(0, 0), text_, shown, cfg, look, k, 1.0f); });
}

bool InputOverlayWindow::ApplyEdit(RECT area, InputOverlayConfig& cfg) {
    RECT r;
    int kind = 0;
    if (!panel_.TakeEdit(r, kind)) return false;
    if (kind != 0 && lastSize_.cx > 0)
        cfg.scale = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(cfg.scale * (r.right - r.left) / double(lastSize_.cx))), 50, 300);
    const float aw = static_cast<float>(std::max<LONG>(1, area.right - area.left));
    const float ah = static_cast<float>(std::max<LONG>(1, area.bottom - area.top));
    cfg.place.custom = true;
    cfg.place.x = std::clamp((r.left - area.left) / aw, 0.0f, 1.0f);
    cfg.place.y = std::clamp((r.top - area.top) / ah, 0.0f, 1.0f);
    return true;
}
