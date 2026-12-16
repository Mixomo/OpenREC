// Keyboard and mouse activity for the keys/mouse overlay and the click effects of the cursor.
// Low-level hooks (WH_KEYBOARD_LL / WH_MOUSE_LL) on a thread of their own, installed only while
// something needs them. Nothing is stored or sent anywhere: the monitor keeps the last few seconds
// in memory for drawing.
#pragma once

#include "config.h"
#include "overlay.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

struct KeyChord {
    std::vector<std::wstring> keys;   // e.g. {"Ctrl", "Shift", "S"}; typed text is one entry ("hola")
    bool text = false;                // plain typing merged into one cap
    int count = 1;                    // repeats of the same chord
    int64_t timeMs = 0;               // last press
    bool held = false;                // a key of the chord is still down
};

struct ClickMark {
    int button = 0;                   // 0 left, 1 right, 2 middle, 3/4 side buttons
    POINT pt{};                       // screen coordinates (physical pixels)
    int64_t timeMs = 0;
};

struct InputSnapshot {
    int64_t nowMs = 0;
    std::vector<KeyChord> chords;     // oldest first, the last few seconds
    std::vector<std::wstring> heldModifiers;
    bool buttons[5] = {};             // currently pressed mouse buttons
    int64_t buttonTime[5] = {};       // last press of each button
    int wheel = 0;                    // last wheel direction (+1 up / -1 down, +2 right / -2 left)
    int64_t wheelTime = 0;
    std::vector<ClickMark> clicks;    // presses of the last second
};

int64_t InputNowMs();

class InputMonitor {
public:
    // Reference counted: hooks are installed while at least one user holds them.
    static void Acquire();
    static void Release();
    static bool Active();
    static InputSnapshot Snapshot(bool combosOnly, uint32_t keepMs);
    // Test hooks (selftest): feed events without touching the system input.
    static void InjectKey(UINT vk, bool down);
    static void InjectButton(int button, bool down, POINT pt);
    static void InjectWheel(int dir);
};

// Draws the keys / mouse panel. Returns its size (when rt is null only measures).
D2D1_SIZE_F PaintInputPanel(ID2D1RenderTarget* rt, D2D1_POINT_2F origin, TextKit& text, const InputSnapshot& in,
                            const InputOverlayConfig& cfg, const OverlayConfig& look, float scale, float boost);

// Burns the keys/mouse panel into a frame.
void DrawInputPanel(FrameDecorator& dec, TextKit& text, const InputSnapshot& in, const InputOverlayConfig& cfg,
                    const OverlayConfig& look);

// The keys/mouse panel on screen.
class InputOverlayWindow {
public:
    bool Create(HINSTANCE inst, std::wstring& error);
    void Show(const InputSnapshot& in, RECT area, const InputOverlayConfig& cfg, const OverlayConfig& look);
    void Hide() { panel_.Hide(); }
    void Destroy() { panel_.Destroy(); }
    HWND Hwnd() const { return panel_.Hwnd(); }
    PanelWindow& Panel() { return panel_; }
    bool ApplyEdit(RECT area, InputOverlayConfig& cfg);

private:
    PanelWindow panel_;
    TextKit text_;
    SIZE lastSize_{};
};
