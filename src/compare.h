// Frame rate comparison (Settings::compare): one capture recorded as 2-4 outputs that each take a new
// image at their own rate. The video runs at the highest rate; an output with a lower one keeps its
// last image until its next turn, so the file shows what each rate looks like side by side.
//   Grid:  every output is the whole image at full size in its own cell of a bigger video (2 side by side,
//          3-4 in two rows: 2560x1440 becomes 5120x1440 or 5120x2880).
//   Split: every output is a vertical strip of the same full-size image (2 = left and right halves).
//   Files: every output is a video file of its own; here only the timing and the metrics are kept.
// Each output also keeps its own frame times, for its own metrics panel.
#pragma once

#include "config.h"
#include "telemetry.h"

#include <d3d11_1.h>
#include <wrl/client.h>

#include <cstdint>
#include <deque>
#include <string>

class CompareCompositor {
public:
    // `frame`: description of the captured images (BGRA8 or FP16, same size as the composed image).
    bool Init(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& frame, CompareLayout layout, uint32_t count, const double* fps,
              double videoFps, std::wstring& error);
    // Takes `frame` into the outputs whose turn video frame `index` is (at QPC time `t100ns`) and returns
    // the composed image (owned here).
    ID3D11Texture2D* Compose(ID3D11DeviceContext* ctx, ID3D11Texture2D* frame, uint64_t index, int64_t t100ns) {
        return ComposeMask(ctx, frame, Due(index), t100ns);
    }
    // The same for the outputs in `due` (bit i = output i).
    ID3D11Texture2D* ComposeMask(ID3D11DeviceContext* ctx, ID3D11Texture2D* frame, uint32_t due, int64_t t100ns);
    // Variable frame rate (no fixed video frames): the outputs whose own clock passed a whole frame since
    // their last image, at recorded time `rec100ns`. Took() marks them as having taken it.
    uint32_t DueAt(int64_t rec100ns) const;
    void Took(uint32_t mask, int64_t rec100ns);
    // Bit i set: output i takes an image at video frame `index` (its own clock passes a whole frame).
    uint32_t Due(uint64_t index) const;
    // Frame number of output i at video frame `index` (its own timeline).
    uint64_t OutputIndex(uint32_t i, uint64_t index) const { return static_cast<uint64_t>(index * fps_[i] / videoFps_); }
    void Record(uint32_t i, int64_t t100ns);   // output i took an image (Files: done by the recorder)
    UINT CanvasWidth() const { return canvasW_; }
    UINT CanvasHeight() const { return canvasH_; }
    uint32_t Count() const { return count_; }
    CompareLayout Layout() const { return layout_; }
    RECT Area(uint32_t i) const { return area_[i]; }   // where output i is in the composed image
    double Fps(uint32_t i) const { return fps_[i]; }
    // Frame rate, frame times and lows of output i, as the metrics panel shows them.
    FrameMetrics Metrics(uint32_t i, int64_t now100ns);

private:
    void Draw(ID3D11DeviceContext* ctx, uint32_t i);

    CompareLayout layout_ = CompareLayout::Off;
    uint32_t count_ = 0;
    double videoFps_ = 60;
    double fps_[kMaxCompare] = {};
    int64_t lastSlot_[kMaxCompare] = {-1, -1, -1, -1};   // variable frame rate: frame of each output's clock last taken
    RECT area_[kMaxCompare] = {};
    UINT w_ = 0, h_ = 0, canvasW_ = 0, canvasH_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> src_, canvas_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    struct Times {
        std::deque<int64_t> t;           // when the output took an image (100 ns), last ~60 s
        std::deque<float> perSecond;     // frame rate, one sample per second
        int64_t lastSecond = 0;
        int64_t lastLows = 0;
        float low1 = 0, low01 = 0;
    } times_[kMaxCompare];
};
