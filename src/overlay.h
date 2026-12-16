// Floating panels (metrics overlay, keys/mouse overlay) and the drawing they share.
//   OverlayPainter: lays out and draws the metrics panel with Direct2D.
//   FrameDecorator: draws onto the captured frames before encoding (metrics, keys, cursor),
//                   including a blurred backdrop behind panels.
//   PanelWindow:    a top-most, click-through window on screen, composed with DirectComposition
//                   (per-pixel alpha, optional DWM blur behind), excluded from every capture
//                   (WDA_EXCLUDEFROMCAPTURE) so it never ends up in a recording twice. In edit
//                   mode it can be dragged and resized with the mouse.
#pragma once

#include "config.h"
#include "telemetry.h"

#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <functional>
#include <string>

struct OverlayStyle {
    const OverlayConfig* cfg = nullptr;
    float scale = 1.0f;     // pixels per layout unit (1.0 = sized for a 1080p frame)
    float boost = 1.0f;     // brightness multiplier (scRGB targets)
    bool editing = false;   // on-screen edit mode: draw a hint
};

// Shared text formats (one family, a few sizes), rebuilt when the family or size changes.
class TextKit {
public:
    bool Init(std::wstring& error);
    enum Size { Hero, Title, Body, Caption, Micro, Count };
    IDWriteTextFormat* Get(Size s) const { return formats_[s].Get(); }
    void Ensure(const std::wstring& family, float px);   // px = pixels per layout unit * font size factor
    float TextWidth(Size s, const std::wstring& text);
    IDWriteFactory* Factory() const { return dwrite_.Get(); }

private:
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> formats_[Count];
    std::wstring family_;
    float px_ = 0;
};

class OverlayPainter {
public:
    bool Init(std::wstring& error) { return text_.Init(error); }
    D2D1_SIZE_F Measure(const OverlayData& d, const OverlayStyle& s);
    // `background`: draw the tinted panel (false when the caller already drew a backdrop).
    void Paint(ID2D1RenderTarget* rt, D2D1_POINT_2F origin, const OverlayData& d, const OverlayStyle& s);

private:
    float Layout(ID2D1RenderTarget* rt, D2D1_POINT_2F o, const OverlayData& d, const OverlayStyle& s);
    float Width(const OverlayStyle& s) const;
    TextKit text_;
};

// Colour helpers shared by the painters.
D2D1_COLOR_F Rgb(uint32_t rgb, float alpha = 1.0f, float boost = 1.0f);
// Panel background (tint + hairline border), Fluent style.
void PaintPanelBackground(ID2D1RenderTarget* rt, D2D1_RECT_F r, const OverlayConfig& cfg, float scale, float boost);
// Top-left of a panel of `size` inside `area`.
POINT PlacePanel(const PanelPlacement& p, RECT area, SIZE size, int margin);

class FrameDecorator {
public:
    bool Init(ID3D11Device* device, std::wstring& error);
    // Starts drawing onto `target` (a BIND_RENDER_TARGET texture of the device, BGRA8 or FP16 scRGB).
    ID2D1DeviceContext* Begin(ID3D11Texture2D* target);
    // Blurs what is already in the target under `r` (rounded by `corner`), as a backdrop for a panel.
    void BlurBehind(D2D1_RECT_F r, float sigma, float corner);
    void End();
    ID2D1DeviceContext* Ctx() const { return target_ ? ctx_.Get() : nullptr; }   // between Begin and End
    bool Fp16() const { return fp16_; }
    float Boost() const { return fp16_ ? 2.5f : 1.0f; }   // scRGB 1.0 = 80 nits; ~200 nits reads well in HDR
    UINT Width() const { return width_; }
    UINT Height() const { return height_; }
    ID2D1Factory1* Factory() const { return factory_.Get(); }

private:
    Microsoft::WRL::ComPtr<ID3D11Device> d3d_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dCtx_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> factory_;
    Microsoft::WRL::ComPtr<ID2D1Device> device_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> ctx_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> scratch_;   // copy of the area behind a panel
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> scratchBmp_;
    Microsoft::WRL::ComPtr<ID2D1Effect> blur_;
    ID3D11Texture2D* target_ = nullptr;
    ID3D11Texture2D* bitmapFor_ = nullptr;
    bool fp16_ = false;
    UINT width_ = 0, height_ = 0;
};

// Burns the metrics panel into a frame.
// `area`: the part of the frame the panel belongs to (a comparison output); null = the whole frame.
void DrawMetricsPanel(FrameDecorator& dec, OverlayPainter& painter, const OverlayData& data, const OverlayConfig& cfg,
                      const RECT* area = nullptr);

class PanelWindow {
public:
    ~PanelWindow();
    bool Create(HINSTANCE inst, const wchar_t* title, std::wstring& error);
    // Moves the window to x,y (screen), sizes it w x h and redraws it with `paint` (origin 0,0).
    void Present(int x, int y, int w, int h, bool blur, float corner, const std::function<void(ID2D1RenderTarget*)>& paint);
    void Hide();
    void Destroy();
    HWND Hwnd() const { return hwnd_; }
    // Edit mode: the window takes the mouse (drag = move, right edge = width, bottom-right corner = scale).
    void SetEditable(bool on);
    bool Editable() const { return editable_; }
    // After a move / resize ends: the new screen rectangle and what was done
    // (0 = moved, 1 = width changed from the right edge, 2 = scaled from the bottom-right corner).
    bool TakeEdit(RECT& rect, int& kind);
    bool InSizeMove() const { return sizeMove_; }

private:
    static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l);
    bool EnsureSwapChain(UINT w, UINT h);
    void ApplyBlur(bool on, float corner, int w, int h);

    HWND hwnd_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Device> d3d_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_;
    Microsoft::WRL::ComPtr<IUnknown> dcompDevice_, dcompTarget_, dcompVisual_;   // IDComposition*
    Microsoft::WRL::ComPtr<ID2D1Factory1> factory_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDevice_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> ctx_;
    UINT swapW_ = 0, swapH_ = 0;
    bool visible_ = false, editable_ = false, sizeMove_ = false, resizing_ = false;
    bool blurOn_ = false;
    int blurW_ = 0, blurH_ = 0;
    float blurCorner_ = -1;
    bool editDone_ = false;
    int editKind_ = 0;
    RECT editRect_{};
};

// The metrics overlay on screen.
class OverlayWindow {
public:
    bool Create(HINSTANCE inst, std::wstring& error);
    // Places the panel in `area` (screen coordinates) as configured and repaints it.
    void Show(const OverlayData& data, RECT area, const OverlayConfig& cfg);
    void Hide() { panel_.Hide(); }
    void Destroy() { panel_.Destroy(); }
    HWND Hwnd() const { return panel_.Hwnd(); }
    PanelWindow& Panel() { return panel_; }
    // Applies a finished drag / resize to `cfg`; returns true when it changed.
    bool ApplyEdit(RECT area, OverlayConfig& cfg);

private:
    PanelWindow panel_;
    OverlayPainter painter_;
    float lastScale_ = 1.0f;
    SIZE lastSize_{};
};


// Short messages on screen, never captured: the countdown before a recording (big number in the
// middle of the area about to be recorded) and the "saved" notice after one.
class NoticeWindow {
public:
    bool Create(HINSTANCE inst, std::wstring& error);
    // `seconds` left; `fraction` = how much of the current second is still to go (ring).
    void ShowCountdown(RECT area, int seconds, float fraction);
    // Pill with a round coloured badge (check mark or "!") and two lines, at the top centre of `area`.
    void ShowMessage(RECT area, bool ok, const std::wstring& title, const std::wstring& detail);
    void Hide() { panel_.Hide(); }
    void Destroy() { panel_.Destroy(); }
    HWND Hwnd() const { return panel_.Hwnd(); }

private:
    IDWriteTextFormat* Format(float px, bool bold);
    PanelWindow panel_;
    TextKit text_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> formats_[2];
    float formatPx_[2] = {0, 0};
};
