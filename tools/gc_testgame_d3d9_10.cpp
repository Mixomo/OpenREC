// Direct3D 9 / 9Ex / 10 modes of the game-capture test game (see gc_testgame.cpp): same image, so the
// recording is checked by the frame number drawn in the top-left corner.
#include "gc_testgame.h"

#include <d3d10_1.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

int RunD3D9(HWND hwnd, UINT W, UINT H, bool ex, bool msaa, double fps, double seconds) {
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE;
    pp.BackBufferWidth = W;
    pp.BackBufferHeight = H;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = ex ? 2 : 1;
    pp.SwapEffect = ex && !msaa ? D3DSWAPEFFECT_FLIPEX : D3DSWAPEFFECT_DISCARD;
    pp.MultiSampleType = msaa ? D3DMULTISAMPLE_4_SAMPLES : D3DMULTISAMPLE_NONE;
    pp.hDeviceWindow = hwnd;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    const DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING;
    ComPtr<IDirect3DDevice9> dev;
    ComPtr<IDirect3DDevice9Ex> devEx;
    if (ex) {
        ComPtr<IDirect3D9Ex> d3d;
        if (FAILED(Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d))) return 30;
        if (FAILED(d3d->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, flags, &pp, nullptr, &devEx))) return 31;
        dev = devEx;
    } else {
        ComPtr<IDirect3D9> d3d;
        d3d.Attach(Direct3DCreate9(D3D_SDK_VERSION));
        if (!d3d) return 30;
        if (FAILED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, flags, &pp, &dev))) return 31;
    }
    Limiter limiter(fps);
    for (uint64_t frame = 0; !g_quit; ++frame) {
        PumpMessages();
        if (seconds > 0 && frame >= static_cast<uint64_t>(seconds * fps)) break;
        dev->BeginScene();
        for (const Box& b : Scene(frame, W, H, false)) {
            const D3DRECT r{b.l, b.t, b.r, b.b};
            dev->Clear(1, &r, D3DCLEAR_TARGET, D3DCOLOR_COLORVALUE(b.c[0], b.c[1], b.c[2], b.c[3]), 1.0f, 0);
        }
        dev->EndScene();
        limiter.Wait(frame);
        if (devEx) devEx->PresentEx(nullptr, nullptr, nullptr, nullptr, 0);
        else dev->Present(nullptr, nullptr, nullptr, nullptr);
    }
    return 0;
}

namespace {
constexpr char kShader[] = R"(
cbuffer C : register(b0) { float4 color; };
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 ps() : SV_Target { return color; }
)";
} // namespace

// Boxes drawn as full-viewport triangles (Direct3D 10 cannot clear a rectangle).
int RunD3D10(HWND hwnd, UINT W, UINT H, bool msaa, double fps, double seconds) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferDesc.Width = W;
    sd.BufferDesc.Height = H;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc = {msaa ? 4u : 1u, 0};
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.OutputWindow = hwnd;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    ComPtr<ID3D10Device1> dev;
    ComPtr<IDXGISwapChain> sc;
    if (FAILED(D3D10CreateDeviceAndSwapChain1(nullptr, D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0, D3D10_FEATURE_LEVEL_10_1, D3D10_1_SDK_VERSION,
                                              &sd, &sc, &dev)))
        return 40;
    ComPtr<ID3D10Texture2D> bb;
    ComPtr<ID3D10RenderTargetView> rtv;
    if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&bb))) || FAILED(dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv))) return 41;
    ComPtr<ID3DBlob> vsb, psb;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "t", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, nullptr)) ||
        FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "t", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, nullptr)))
        return 42;
    ComPtr<ID3D10VertexShader> vs;
    ComPtr<ID3D10PixelShader> ps;
    dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), &vs);
    dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), &ps);
    D3D10_BUFFER_DESC bd{16, D3D10_USAGE_DEFAULT, D3D10_BIND_CONSTANT_BUFFER, 0, 0};
    ComPtr<ID3D10Buffer> cb;
    dev->CreateBuffer(&bd, nullptr, &cb);
    Limiter limiter(fps);
    for (uint64_t frame = 0; !g_quit; ++frame) {
        PumpMessages();
        if (seconds > 0 && frame >= static_cast<uint64_t>(seconds * fps)) break;
        dev->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        dev->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        dev->IASetInputLayout(nullptr);
        dev->VSSetShader(vs.Get());
        dev->PSSetShader(ps.Get());
        dev->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
        for (const Box& b : Scene(frame, W, H, false)) {
            D3D10_VIEWPORT vp{b.l, b.t, static_cast<UINT>(b.r - b.l), static_cast<UINT>(b.b - b.t), 0, 1};
            dev->RSSetViewports(1, &vp);
            dev->UpdateSubresource(cb.Get(), 0, nullptr, b.c, 0, 0);
            dev->Draw(3, 0);
        }
        limiter.Wait(frame);
        sc->Present(0, 0);
    }
    return 0;
}
