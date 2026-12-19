#include "compare.h"

#include "i18n.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <numeric>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr int64_t kSecond = 10'000'000;

// A full-screen triangle that samples the captured image: drawn into a cell's viewport it scales the
// whole image into it; with a scissor rectangle it copies one strip at full size.
constexpr char kShader[] = R"(
Texture2D src : register(t0);
SamplerState smp : register(s0);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V VS(uint id : SV_VertexID) {
    V v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.pos = float4(v.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return v;
}
float4 PS(V v) : SV_Target { return float4(src.SampleLevel(smp, v.uv, 0).rgb, 1.0); }
)";

HRESULT Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& blob, std::wstring& error) {
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(kShader, sizeof(kShader) - 1, "compare", nullptr, nullptr, entry, target,
                                  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
    if (FAILED(hr)) error = trw(L"Falló la compilación del shader de comparación", L"Comparison shader compile failed");
    return hr;
}

} // namespace

bool CompareCompositor::Init(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& frame, CompareLayout layout, uint32_t count,
                             const double* fps, double videoFps, std::wstring& error) {
    layout_ = layout;
    count_ = layout == CompareLayout::Split ? 2 : std::clamp<uint32_t>(count, 2, kMaxCompare);   // split: A / B halves
    videoFps_ = std::max(1.0, videoFps);
    w_ = frame.Width;
    h_ = frame.Height;
    for (uint32_t i = 0; i < count_; ++i) fps_[i] = std::clamp(fps[i], 1.0, videoFps_);
    for (auto& t : times_) t = Times{};

    // Where each output goes. Grid: every cell is the whole image at full size, 2 side by side, 3-4 in two
    // rows (a third one in the middle of the second row). Split: strips of one image. Files: every
    // output is a file of its own with the whole image.
    const LONG W = static_cast<LONG>(w_), H = static_cast<LONG>(h_);
    canvasW_ = w_;
    canvasH_ = h_;
    if (layout_ == CompareLayout::Grid) {
        canvasW_ = 2 * w_;
        canvasH_ = count_ > 2 ? 2 * h_ : h_;
    }
    for (uint32_t i = 0; i < count_; ++i) {
        if (layout_ == CompareLayout::Split) {
            area_[i] = RECT{static_cast<LONG>(W * i / count_), 0, static_cast<LONG>(W * (i + 1) / count_), H};
        } else if (layout_ == CompareLayout::Grid) {
            const LONG col = static_cast<LONG>(i % 2), row = static_cast<LONG>(i / 2);
            const LONG x = (count_ == 3 && i == 2) ? W / 2 : col * W;
            area_[i] = RECT{x, row * H, x + W, row * H + H};
        } else {
            area_[i] = RECT{0, 0, W, H};
        }
    }
    if (layout_ == CompareLayout::Files) return true;   // nothing to compose

    D3D11_TEXTURE2D_DESC td = frame;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.CPUAccessFlags = 0;
    td.MiscFlags = 0;
    D3D11_TEXTURE2D_DESC cd = td;
    cd.Width = canvasW_;
    cd.Height = canvasH_;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &src_)) || FAILED(dev->CreateTexture2D(&cd, nullptr, &canvas_)) ||
        FAILED(dev->CreateShaderResourceView(src_.Get(), nullptr, &srv_)) ||
        FAILED(dev->CreateRenderTargetView(canvas_.Get(), nullptr, &rtv_))) {
        error = trw(L"No se pudieron crear las texturas de comparación", L"Comparison textures could not be created");
        return false;
    }
    ComPtr<ID3DBlob> vsb, psb;
    if (FAILED(Compile("VS", "vs_5_0", vsb, error)) || FAILED(Compile("PS", "ps_5_0", psb, error))) return false;
    if (FAILED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_))) {
        error = trw(L"Falló la creación del shader de comparación", L"Comparison shader creation failed");
        return false;
    }
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;   // always drawn 1:1
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE;
    if (FAILED(dev->CreateSamplerState(&sd, &sampler_)) || FAILED(dev->CreateRasterizerState(&rd, &raster_))) {
        error = trw(L"Falló la creación del muestreador de comparación", L"Comparison sampler creation failed");
        return false;
    }
    ComPtr<ID3D11DeviceContext> ctx;
    dev->GetImmediateContext(&ctx);
    const float black[4] = {0, 0, 0, 1};
    ctx->ClearRenderTargetView(rtv_.Get(), black);
    return true;
}

uint32_t CompareCompositor::Due(uint64_t index) const {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < count_; ++i)
        if (index == 0 || OutputIndex(i, index) != OutputIndex(i, index - 1)) mask |= 1u << i;
    return mask;
}

void CompareCompositor::Record(uint32_t i, int64_t t100ns) {
    Times& tm = times_[i];
    tm.t.push_back(t100ns);
    while (!tm.t.empty() && tm.t.front() < t100ns - 60 * kSecond) tm.t.pop_front();
}

void CompareCompositor::Draw(ID3D11DeviceContext* ctx, uint32_t i) {
    const RECT& a = area_[i];
    D3D11_VIEWPORT vp{};
    if (layout_ == CompareLayout::Split) {   // the whole image, cut to the strip
        vp.Width = static_cast<float>(w_);
        vp.Height = static_cast<float>(h_);
    } else {                                 // the whole image in its cell
        vp.TopLeftX = static_cast<float>(a.left);
        vp.TopLeftY = static_cast<float>(a.top);
        vp.Width = static_cast<float>(a.right - a.left);
        vp.Height = static_cast<float>(a.bottom - a.top);
    }
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(1, &a);
    ctx->Draw(3, 0);
}

uint32_t CompareCompositor::DueAt(int64_t rec100ns) const {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < count_; ++i)
        if (static_cast<int64_t>(rec100ns * fps_[i] / kSecond) != lastSlot_[i]) mask |= 1u << i;
    return mask;
}

void CompareCompositor::Took(uint32_t mask, int64_t rec100ns) {
    for (uint32_t i = 0; i < count_; ++i)
        if (mask & (1u << i)) lastSlot_[i] = static_cast<int64_t>(rec100ns * fps_[i] / kSecond);
}

ID3D11Texture2D* CompareCompositor::ComposeMask(ID3D11DeviceContext* ctx, ID3D11Texture2D* frame, uint32_t due, int64_t t100ns) {
    if (due) {
        ctx->CopyResource(src_.Get(), frame);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(vs_.Get(), nullptr, 0);
        ctx->PSSetShader(ps_.Get(), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, srv_.GetAddressOf());
        ctx->PSSetSamplers(0, 1, sampler_.GetAddressOf());
        ctx->RSSetState(raster_.Get());
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
        for (uint32_t i = 0; i < count_; ++i)
            if (due & (1u << i)) {
                Draw(ctx, i);
                Record(i, t100ns);
            }
        // Split: a thin line between the strips, so the cut is visible on still images too.
        if (layout_ == CompareLayout::Split) {
            ComPtr<ID3D11DeviceContext1> ctx1;
            if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) {
                const LONG lw = std::max<LONG>(2, static_cast<LONG>(h_ / 540));
                D3D11_RECT lines[kMaxCompare];
                UINT n = 0;
                for (uint32_t i = 1; i < count_; ++i)
                    lines[n++] = D3D11_RECT{area_[i].left - lw / 2, 0, area_[i].left - lw / 2 + lw, static_cast<LONG>(h_)};
                const float grey[4] = {0.75f, 0.75f, 0.75f, 1.0f};
                ctx1->ClearView(rtv_.Get(), grey, lines, n);
            }
        }
        ID3D11ShaderResourceView* noSrv = nullptr;
        ctx->PSSetShaderResources(0, 1, &noSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->RSSetState(nullptr);
    }
    return canvas_.Get();
}

FrameMetrics CompareCompositor::Metrics(uint32_t i, int64_t now100ns) {
    FrameMetrics m;
    m.app = trw(L"Salida ", L"Output ") + std::to_wstring(i + 1) + L"  ·  " + FromUtf8(RateText(fps_[i])) + L" fps";
    m.source = trw(L"ritmo de esta salida", L"this output's pace");
    Times& tm = times_[i];
    if (tm.t.size() < 3) return m;
    const int64_t last = tm.t.back();
    size_t inLastSecond = 0;
    double sum = 0;
    std::vector<float> recent;   // newest first
    std::vector<float> all;   // every frame time in the window (for the lows)
    all.reserve(tm.t.size());
    for (size_t k = tm.t.size() - 1; k > 0; --k) {
        const float ms = static_cast<float>((tm.t[k] - tm.t[k - 1]) / 10'000.0);
        if (ms <= 0 || ms > 5000) continue;
        all.push_back(ms);
        if (recent.size() < 240) recent.push_back(ms);
        if (tm.t[k] > last - kSecond) { ++inLastSecond; sum += ms; }
    }
    if (recent.empty() || !inLastSecond) return m;
    m.valid = true;
    m.frameMs = static_cast<float>(sum / inLastSecond);
    m.fps = m.frameMs > 0 ? 1000.0f / m.frameMs : 0;
    m.history.assign(recent.rbegin(), recent.rend());
    if (last - tm.lastSecond >= kSecond) {
        tm.perSecond.push_back(m.fps);
        if (tm.perSecond.size() > 3600) tm.perSecond.pop_front();
        tm.lastSecond = last;
    }
    if (!tm.perSecond.empty()) {
        m.avgFps = std::accumulate(tm.perSecond.begin(), tm.perSecond.end(), 0.0f) / tm.perSecond.size();
        m.minFps = *std::min_element(tm.perSecond.begin(), tm.perSecond.end());
        m.maxFps = *std::max_element(tm.perSecond.begin(), tm.perSecond.end());
    }
    // 1 % / 0.1 % lows over the last 60 s: a sort, so only 4 times a second
    if (now100ns - tm.lastLows >= kSecond / 4) {
        tm.lastLows = now100ns;
        std::sort(all.begin(), all.end());
        auto pct = [&](double p) { return all[std::min(all.size() - 1, static_cast<size_t>(all.size() * p))]; };
        tm.low1 = 1000.0f / pct(0.99);
        tm.low01 = 1000.0f / pct(0.999);
    }
    m.low1 = tm.low1;
    m.low01 = tm.low01;
    return m;
}
