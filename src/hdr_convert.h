// Converts the FP16 scRGB desktop (what Desktop Duplication returns while Windows HDR is on) into
// a format the D3D11 Video Processor accepts:
//   HDR10: R10G10B10A2, BT.2020 primaries, SMPTE ST 2084 (PQ)
//   SDR:   B8G8R8A8 sRGB, scaled by the Windows "SDR content brightness" white level, soft highlight roll-off
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <string>
#include <vector>

class ScRgbConverter {
public:
    bool Init(ID3D11Device* device, bool hdr10, UINT width, UINT height, float sdrWhiteNits, std::wstring& error);
    void Convert(ID3D11DeviceContext* ctx, ID3D11Texture2D* scRgbSource);
    ID3D11Texture2D* Output() const { return output_.Get(); }

private:
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> output_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
    ID3D11Texture2D* srvFor_ = nullptr;
    UINT width_ = 0, height_ = 0;
};

// Converts the HDR10 RGB image (R10G10B10A2, PQ, BT.2020) to P010 YCbCr (BT.2020 non-constant
// luminance, limited range) with scaling and letterboxing, writing both planes through render
// target views. Used instead of the Video Processor for HDR10: NVIDIA's VP copies RGB into Y/Cb/Cr
// without applying the matrix when the input colour space is RGB_FULL_G2084_NONE_P2020.
class Bt2020YuvWriter {
public:
    bool Init(ID3D11Device* device, ID3D11Texture2D* source, UINT outWidth, UINT outHeight, const RECT& destRect, std::wstring& error);
    bool Write(ID3D11DeviceContext* ctx, ID3D11Texture2D* p010Target);

private:
    struct Views {
        ID3D11Texture2D* tex = nullptr;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> luma, chroma;
    };
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psY_, psUV_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
    std::vector<Views> views_;   // one entry per encoder surface (pool textures are reused)
    UINT outW_ = 0, outH_ = 0;
};

// Windows SDR white level (nits) for the display with this GDI name (e.g. "\\.\DISPLAY1"); 80 if unknown.
float SdrWhiteNits(const std::wstring& gdiDeviceName);
