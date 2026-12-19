#include "i18n.h"
#include "hdr_convert.h"

#include <windows.h>
#include <d3dcompiler.h>

#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

const char kShader[] = R"(
Texture2D<float4> src : register(t0);
cbuffer Params : register(b0) { float sdrWhiteScale; float hdr10; float2 pad; };

struct VSOut { float4 pos : SV_Position; };
VSOut VS(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float3 PqEncode(float3 nits) {
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    float3 y = pow(saturate(nits / 10000.0), m1);
    return pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
}

float3 SrgbEncode(float3 l) {
    l = saturate(l);
    return l <= 0.0031308 ? 12.92 * l : 1.055 * pow(l, 1.0 / 2.4) - 0.055;
}

float4 PS(VSOut i) : SV_Target {
    float3 c = max(src.Load(int3(i.pos.xy, 0)).rgb, 0.0);   // scRGB: linear BT.709, 1.0 = 80 nits
    if (hdr10 > 0.5) {
        const float3x3 bt709to2020 = { 0.627404, 0.329283, 0.043313,
                                       0.069097, 0.919540, 0.011362,
                                       0.016391, 0.088013, 0.895595 };
        return float4(PqEncode(mul(bt709to2020, c) * 80.0), 1.0);
    }
    // SDR: Windows' SDR white maps to 1.0; highlights above 0.8 roll off smoothly instead of clipping.
    float3 l = c / sdrWhiteScale;
    float3 knee = 0.8 + 0.2 * (1.0 - exp(-(l - 0.8) / 0.2));
    l = l <= 0.8 ? l : knee;
    return float4(SrgbEncode(l), 1.0);
}
)";

const char kYuvShader[] = R"(
Texture2D<float4> src : register(t0);
SamplerState lin : register(s0);
// dst: letterbox rectangle in output pixels (x0, y0, x1, y1)
cbuffer Params : register(b0) { float4 dst; };

struct VSOut { float4 pos : SV_Position; };
VSOut VS(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

static const float kUnit = 64.0 / 65535.0;   // P010 keeps the 10-bit code in the top bits

bool Inside(float2 p) { return all(p >= dst.xy) && all(p < dst.zw); }
float3 Fetch(float2 p) { return src.SampleLevel(lin, (p - dst.xy) / (dst.zw - dst.xy), 0).rgb; }

float PSY(VSOut i) : SV_Target {
    float2 p = i.pos.xy;
    if (!Inside(p)) return 64.0 * kUnit;
    float3 c = Fetch(p);
    float y = dot(c, float3(0.2627, 0.6780, 0.0593));
    return round(64.0 + 876.0 * y) * kUnit;
}

float2 PSUV(VSOut i) : SV_Target {
    // Chroma siting "left": co-sited with the even luma column, between the two luma rows.
    float2 p = float2(i.pos.x * 2.0 - 0.5, i.pos.y * 2.0);
    if (!Inside(p)) return float2(512.0, 512.0) * kUnit;
    float3 c = Fetch(p);
    float y = dot(c, float3(0.2627, 0.6780, 0.0593));
    float cb = (c.b - y) / 1.8814, cr = (c.r - y) / 1.4746;
    return round(512.0 + 896.0 * float2(cb, cr)) * kUnit;
}
)";

HRESULT CompileSrc(const char* srcText, size_t len, const char* entry, const char* target, ComPtr<ID3DBlob>& blob,
                   std::wstring& error) {
    ComPtr<ID3DBlob> errors;
    HRESULT hr = D3DCompile(srcText, len, "openrec", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                            &blob, &errors);
    if (FAILED(hr)) {
        error = trw(L"Falló la compilación del shader", L"Shader compile failed");
        if (errors) {
            std::string msg(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
            error += L": " + std::wstring(msg.begin(), msg.end());
        }
    }
    return hr;
}

HRESULT Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& blob, std::wstring& error) {
    ComPtr<ID3DBlob> errors;
    HRESULT hr = D3DCompile(kShader, sizeof(kShader) - 1, "scrgb", nullptr, nullptr, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
    if (FAILED(hr)) {
        error = trw(L"Falló la compilación del shader HDR", L"HDR shader compile failed");
        if (errors) {
            std::string msg(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
            error += L": " + std::wstring(msg.begin(), msg.end());
        }
    }
    return hr;
}

} // namespace

bool ScRgbConverter::Init(ID3D11Device* device, bool hdr10, UINT width, UINT height, float sdrWhiteNits, std::wstring& error) {
    device_ = device;
    width_ = width;
    height_ = height;
    ComPtr<ID3DBlob> vsb, psb;
    if (FAILED(Compile("VS", "vs_5_0", vsb, error)) || FAILED(Compile("PS", "ps_5_0", psb, error))) return false;
    if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_))) {
        error = trw(L"Falló la creación del shader HDR", L"HDR shader creation failed");
        return false;
    }
    const float params[4] = {sdrWhiteNits / 80.0f, hdr10 ? 1.0f : 0.0f, 0, 0};
    D3D11_BUFFER_DESC bd{sizeof(params), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init{params, 0, 0};
    if (FAILED(device->CreateBuffer(&bd, &init, &constants_))) { error = trw(L"Falló la configuración HDR", L"HDR constants failed"); return false; }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = hdr10 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &output_)) || FAILED(device->CreateRenderTargetView(output_.Get(), nullptr, &rtv_))) {
        error = trw(L"Falló el destino de conversión HDR", L"HDR conversion target failed");
        return false;
    }
    return true;
}

void ScRgbConverter::Convert(ID3D11DeviceContext* ctx, ID3D11Texture2D* source) {
    if (source != srvFor_) {
        srv_.Reset();
        device_->CreateShaderResourceView(source, nullptr, &srv_);
        srvFor_ = source;
    }
    D3D11_VIEWPORT vp{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    ID3D11RenderTargetView* rtv = rtv_.Get();
    ID3D11ShaderResourceView* srv = srv_.Get();
    ID3D11Buffer* cb = constants_.Get();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ps_.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);   // the source is written again next frame
    ID3D11RenderTargetView* noRtv = nullptr;
    ctx->OMSetRenderTargets(1, &noRtv, nullptr);
}

bool Bt2020YuvWriter::Init(ID3D11Device* device, ID3D11Texture2D* source, UINT outWidth, UINT outHeight,
                           const RECT& destRect, std::wstring& error) {
    device_ = device;
    outW_ = outWidth;
    outH_ = outHeight;
    ComPtr<ID3DBlob> vsb, ysb, uvb;
    if (FAILED(CompileSrc(kYuvShader, sizeof(kYuvShader) - 1, "VS", "vs_5_0", vsb, error)) ||
        FAILED(CompileSrc(kYuvShader, sizeof(kYuvShader) - 1, "PSY", "ps_5_0", ysb, error)) ||
        FAILED(CompileSrc(kYuvShader, sizeof(kYuvShader) - 1, "PSUV", "ps_5_0", uvb, error)))
        return false;
    if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(device->CreatePixelShader(ysb->GetBufferPointer(), ysb->GetBufferSize(), nullptr, &psY_)) ||
        FAILED(device->CreatePixelShader(uvb->GetBufferPointer(), uvb->GetBufferSize(), nullptr, &psUV_))) {
        error = trw(L"Falló la creación del shader YCbCr", L"YCbCr shader creation failed");
        return false;
    }
    const float params[4] = {static_cast<float>(destRect.left), static_cast<float>(destRect.top),
                             static_cast<float>(destRect.right), static_cast<float>(destRect.bottom)};
    D3D11_BUFFER_DESC bd{sizeof(params), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init{params, 0, 0};
    if (FAILED(device->CreateBuffer(&bd, &init, &constants_))) { error = trw(L"Falló la configuración YCbCr", L"YCbCr constants failed"); return false; }
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sd, &sampler_))) { error = trw(L"Falló el muestreador YCbCr", L"YCbCr sampler failed"); return false; }
    if (FAILED(device->CreateShaderResourceView(source, nullptr, &srv_))) { error = trw(L"Falló la vista de origen YCbCr", L"YCbCr source view failed"); return false; }
    return true;
}

bool Bt2020YuvWriter::Write(ID3D11DeviceContext* ctx, ID3D11Texture2D* target) {
    Views* v = nullptr;
    for (auto& e : views_)
        if (e.tex == target) v = &e;
    if (!v) {
        Views nv;
        nv.tex = target;
        D3D11_RENDER_TARGET_VIEW_DESC rd{};
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rd.Format = DXGI_FORMAT_R16_UNORM;   // P010 plane 0
        if (FAILED(device_->CreateRenderTargetView(target, &rd, &nv.luma))) return false;
        rd.Format = DXGI_FORMAT_R16G16_UNORM; // P010 plane 1
        if (FAILED(device_->CreateRenderTargetView(target, &rd, &nv.chroma))) return false;
        views_.push_back(std::move(nv));
        v = &views_.back();
    }
    ID3D11ShaderResourceView* srv = srv_.Get();
    ID3D11Buffer* cb = constants_.Get();
    ID3D11SamplerState* smp = sampler_.Get();
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetSamplers(0, 1, &smp);

    ID3D11RenderTargetView* rtv = v->luma.Get();
    D3D11_VIEWPORT vp{0, 0, static_cast<float>(outW_), static_cast<float>(outH_), 0, 1};
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->PSSetShader(psY_.Get(), nullptr, 0);
    ctx->Draw(3, 0);

    rtv = v->chroma.Get();
    vp.Width = static_cast<float>(outW_ / 2);
    vp.Height = static_cast<float>(outH_ / 2);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->PSSetShader(psUV_.Get(), nullptr, 0);
    ctx->Draw(3, 0);

    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
    ID3D11RenderTargetView* noRtv = nullptr;
    ctx->OMSetRenderTargets(1, &noRtv, nullptr);
    return true;
}

float SdrWhiteNits(const std::wstring& gdiDeviceName) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return 80.0f;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
        return 80.0f;
    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = paths[i].sourceInfo.adapterId;
        src.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || gdiDeviceName != src.viewGdiDeviceName) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        white.header.size = sizeof(white);
        white.header.adapterId = paths[i].targetInfo.adapterId;
        white.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS) return white.SDRWhiteLevel / 1000.0f * 80.0f;
    }
    return 80.0f;
}
