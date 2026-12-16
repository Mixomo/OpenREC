#include "cursor.h"

#include <d2d1effects.h>

#include <algorithm>
#include <vector>

using Microsoft::WRL::ComPtr;

uint32_t ClickColour(int button) {
    switch (button) {
        case 0: return 0xE5484D;   // left: OpenRec red
        case 1: return 0x4CC2FF;   // right: blue
        case 2: return 0x6CCB5F;   // middle: green
        default: return 0xF7B955;  // side buttons: amber
    }
}

namespace {

uint32_t Mix(uint32_t a, uint32_t b, float t) {   // 0xRRGGBB, t = share of b
    auto ch = [&](int sh) {
        const float v = ((a >> sh) & 0xFF) * (1 - t) + ((b >> sh) & 0xFF) * t;
        return static_cast<uint32_t>(std::clamp(v, 0.0f, 255.0f)) << sh;
    };
    return ch(16) | ch(8) | ch(0);
}
float EaseOut(float t) { return 1 - (1 - t) * (1 - t) * (1 - t); }

} // namespace

void TouchHeldCircles(std::vector<EffectCircle>& out) {
    // Like Android's "show taps": a light grey translucent disc with a faint darker rim.
    out.push_back({24, 0, 0.42f, 0xE6E6E6});
    out.push_back({24, 1.5f, 0.35f, 0x303030});
}

void ClickEffectCircles(ClickEffect e, int button, float age, bool held, std::vector<EffectCircle>& out) {
    if (age < 0) return;
    const uint32_t col = ClickColour(button);
    switch (e) {
        case ClickEffect::Touch: {
            if (held) return;                  // drawn at the pointer by TouchHeldCircles
            constexpr float life = 220;        // a quick tap stays visible a moment, then fades
            if (age > life) return;
            const float t = age / life, f = 1 - t;
            out.push_back({24 * (1 + 0.12f * t), 0, 0.42f * f, 0xE6E6E6});
            out.push_back({24 * (1 + 0.12f * t), 1.5f, 0.35f * f, 0x303030});
            return;
        }
        case ClickEffect::Ripple: {
            const uint32_t water = Mix(col, 0xFFFFFF, 0.45f);
            // centre splash
            if (age < 240) {
                const float t = age / 240;
                out.push_back({5 + 10 * EaseOut(t), 0, 0.55f * (1 - t), water});
            }
            // three waves, one after another, spreading and thinning like rings on water
            for (int w = 0; w < 3; ++w) {
                constexpr float life = 680;
                const float a = age - w * 110.0f;
                if (a < 0 || a > life) continue;
                const float t = a / life;
                const float fade = (1 - t) * (1 - t * 0.35f) * (w == 0 ? 0.9f : w == 1 ? 0.65f : 0.45f);
                out.push_back({6 + (48 - w * 6) * EaseOut(t), 0.8f + 3.2f * (1 - t), fade, water});
            }
            return;
        }
        default: {   // rings
            if (age > 500) return;
            const float t = age / 500;
            out.push_back({10 + 26 * t, 3.0f * (1 - t * 0.5f), (1 - t) * 0.95f, col});
            if (t < 0.4f) out.push_back({7, 0, (0.4f - t) * 1.2f, col});
            return;
        }
    }
}

namespace {

// 32-bit top-down copy of a bitmap.
bool ReadBits(HBITMAP bmp, int w, int h, std::vector<uint32_t>& out) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    out.assign(static_cast<size_t>(w) * h, 0);
    HDC dc = GetDC(nullptr);
    const int lines = GetDIBits(dc, bmp, 0, h, out.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    return lines == h;
}

} // namespace

bool CursorPainter::LoadShape(ID2D1DeviceContext* ctx, HCURSOR cursor) {
    if (cursor == cached_ && ctx == cachedFor_ && bitmap_) return true;
    bitmap_.Reset();
    cached_ = cursor;
    cachedFor_ = ctx;
    ICONINFO ii{};
    if (!GetIconInfo(cursor, &ii)) return false;
    BITMAP bm{};
    GetObjectW(ii.hbmMask, sizeof(bm), &bm);
    const int w = bm.bmWidth;
    const int h = ii.hbmColor ? bm.bmHeight : bm.bmHeight / 2;   // monochrome: AND mask on top of XOR mask
    std::vector<uint32_t> px(static_cast<size_t>(w) * h, 0), mask;
    bool ok = w > 0 && h > 0;
    if (ok && ii.hbmColor) {
        std::vector<uint32_t> color;
        ok = ReadBits(ii.hbmColor, w, h, color) && ReadBits(ii.hbmMask, w, h, mask);
        bool hasAlpha = false;
        for (uint32_t c : color) hasAlpha |= (c >> 24) != 0;
        for (size_t i = 0; ok && i < px.size(); ++i) {
            uint32_t c = color[i];
            uint32_t a = hasAlpha ? (c >> 24) : ((mask[i] & 0xFFFFFF) ? 0u : 255u);
            if (!hasAlpha) c = (c & 0xFFFFFF) | (a << 24);
            // premultiply
            const uint32_t r = ((c >> 16) & 0xFF) * a / 255, g = ((c >> 8) & 0xFF) * a / 255, b = (c & 0xFF) * a / 255;
            px[i] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    } else if (ok) {
        std::vector<uint32_t> both;
        ok = ReadBits(ii.hbmMask, w, h * 2, both);
        std::vector<uint8_t> invert(px.size(), 0);
        for (size_t i = 0; ok && i < px.size(); ++i) {
            const bool andBit = (both[i] & 0xFFFFFF) != 0, xorBit = (both[i + px.size()] & 0xFFFFFF) != 0;
            if (!andBit) px[i] = xorBit ? 0xFFFFFFFF : 0xFF000000;   // white / black
            else if (xorBit) invert[i] = 1;                          // "invert screen" pixels (I-beam)
        }
        // inverted pixels: black with a white outline, readable on any background
        for (int y = 0; ok && y < h; ++y)
            for (int x = 0; x < w; ++x) {
                if (!invert[static_cast<size_t>(y) * w + x]) continue;
                px[static_cast<size_t>(y) * w + x] = 0xFF000000;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx, ny = y + dy;
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                        uint32_t& n = px[static_cast<size_t>(ny) * w + nx];
                        if (!invert[static_cast<size_t>(ny) * w + nx] && (n >> 24) == 0) n = 0xFFFFFFFF;
                    }
            }
    }
    hotspot_ = POINT{static_cast<LONG>(ii.xHotspot), static_cast<LONG>(ii.yHotspot)};
    size_ = SIZE{w, h};
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (!ok) return false;
    const D2D1_BITMAP_PROPERTIES1 props =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    return SUCCEEDED(ctx->CreateBitmap(D2D1::SizeU(w, h), px.data(), w * 4, &props, &bitmap_));
}

void CursorPainter::Draw(FrameDecorator& dec, POINT origin, CursorMode mode, ClickEffect effect, const InputSnapshot* input) {
    ID2D1DeviceContext* ctx = dec.Ctx();
    if (!ctx || mode == CursorMode::Hide) return;
    const float k = std::max(0.75f, dec.Height() / 1080.0f);
    const float boost = dec.Boost();
    CURSORINFO ci{sizeof(ci)};
    const bool haveCursor = GetCursorInfo(&ci) != FALSE;
    const bool showing = haveCursor && (ci.flags & CURSOR_SHOWING) && ci.hCursor;
    const float cx = static_cast<float>(ci.ptScreenPos.x - origin.x), cy = static_cast<float>(ci.ptScreenPos.y - origin.y);

    // click effects
    if ((mode == CursorMode::Highlight || mode == CursorMode::ClicksOnly) && input) {
        std::vector<EffectCircle> circles;
        auto paint = [&](D2D1_POINT_2F p) {
            for (const auto& c : circles) {
                if (c.alpha <= 0.003f) continue;
                ComPtr<ID2D1SolidColorBrush> b;
                ctx->CreateSolidColorBrush(Rgb(c.rgb, std::min(1.0f, c.alpha), boost), &b);
                if (!b) continue;
                const D2D1_ELLIPSE el = D2D1::Ellipse(p, c.r * k, c.r * k);
                if (c.stroke > 0) ctx->DrawEllipse(el, b.Get(), c.stroke * k);
                else ctx->FillEllipse(el, b.Get());
            }
            circles.clear();
        };
        // the newest press of each button that is still down
        int64_t latest[5] = {-1, -1, -1, -1, -1};
        for (const auto& c : input->clicks)
            if (c.button >= 0 && c.button < 5) latest[c.button] = std::max<int64_t>(latest[c.button], static_cast<int64_t>(c.timeMs));
        bool anyHeld = false;
        for (const auto& c : input->clicks) {
            const bool held = c.button >= 0 && c.button < 5 && input->buttons[c.button] &&
                              static_cast<int64_t>(c.timeMs) == latest[c.button];
            ClickEffectCircles(effect, c.button, static_cast<float>(input->nowMs - c.timeMs), held, circles);
            paint(D2D1::Point2F(static_cast<float>(c.pt.x - origin.x), static_cast<float>(c.pt.y - origin.y)));
        }
        for (bool b : input->buttons) anyHeld |= b;
        if (effect == ClickEffect::Touch && anyHeld && haveCursor) {   // follows the pointer while dragging
            TouchHeldCircles(circles);
            paint(D2D1::Point2F(cx, cy));
        }
    }
    if (!showing || mode == CursorMode::ClicksOnly) return;
    if (mode == CursorMode::Highlight) {
        ComPtr<ID2D1SolidColorBrush> halo;
        ctx->CreateSolidColorBrush(Rgb(0xFFD54F, 0.33f, boost), &halo);
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 24 * k, 24 * k), halo.Get());
    }
    if (!LoadShape(ctx, ci.hCursor)) return;
    const D2D1_POINT_2F at = D2D1::Point2F(cx - hotspot_.x, cy - hotspot_.y);
    if (at.x > static_cast<float>(dec.Width()) || at.y > static_cast<float>(dec.Height()) || at.x + size_.cx < 0 || at.y + size_.cy < 0)
        return;
    if (boost != 1.0f) {   // scRGB target: lift SDR white to a comfortable HDR level
        if (!boost_) ctx->CreateEffect(CLSID_D2D1ColorMatrix, &boost_);
        if (boost_) {
            const D2D1_MATRIX_5X4_F m = D2D1::Matrix5x4F(boost, 0, 0, 0, 0, boost, 0, 0, 0, 0, boost, 0, 0, 0, 0, 1, 0, 0, 0, 0);
            boost_->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m);
            boost_->SetInput(0, bitmap_.Get());
            ctx->DrawImage(boost_.Get(), at);
            return;
        }
    }
    ctx->DrawBitmap(bitmap_.Get(), D2D1::RectF(at.x, at.y, at.x + size_.cx, at.y + size_.cy));
}
