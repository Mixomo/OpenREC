// Mouse pointer drawn into the recording (capture APIs are asked not to include it, so every
// capture mode gets the same pointer and the same options): normal, hidden, highlighted with a
// halo, or no pointer; the last two also draw the clicks with the chosen ClickEffect.
#pragma once

#include "config.h"
#include "input.h"
#include "overlay.h"

#include <windows.h>
#include <d2d1_1.h>
#include <wrl/client.h>

#include <vector>

// One circle of a click effect, in pixels at 1080p (callers scale). stroke 0 = filled disc.
struct EffectCircle {
    float r, stroke, alpha;
    uint32_t rgb;
};
// Circles for one press `ageMs` after it happened (empty once it has faded). `held`: the button is
// still down (Touch then draws the disc at the pointer instead, see TouchHeldCircles).
void ClickEffectCircles(ClickEffect e, int button, float ageMs, bool held, std::vector<EffectCircle>& out);
// Touch: the disc under the pointer while a button is held.
void TouchHeldCircles(std::vector<EffectCircle>& out);
constexpr float kClickEffectMs = 1000;   // longest effect (InputSnapshot keeps a second of presses)

class CursorPainter {
public:
    // `origin`: screen position (physical pixels) of the frame's top-left pixel.
    void Draw(FrameDecorator& dec, POINT origin, CursorMode mode, ClickEffect effect, const InputSnapshot* input);

private:
    bool LoadShape(ID2D1DeviceContext* ctx, HCURSOR cursor);
    HCURSOR cached_ = nullptr;
    ID2D1DeviceContext* cachedFor_ = nullptr;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap_;
    Microsoft::WRL::ComPtr<ID2D1Effect> boost_;
    POINT hotspot_{};
    SIZE size_{};
};

// Click ring colours, shared with the on-screen preview.
uint32_t ClickColour(int button);
