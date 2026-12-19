#include "screenshot.h"

#include "capture.h"
#include "cursor.h"
#include "hdr_convert.h"
#include "input.h"
#include "overlay.h"
#include "recorder.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace {

float HalfToFloat(uint16_t h) {
    const uint32_t sign = (h >> 15) & 1, exp = (h >> 10) & 0x1F, man = h & 0x3FF;
    float v;
    if (exp == 0) v = std::ldexp(static_cast<float>(man), -24);
    else if (exp == 31) v = man ? 0.0f : 65504.0f;
    else v = std::ldexp(static_cast<float>(man | 0x400), static_cast<int>(exp) - 25);
    return sign ? -v : v;
}

uint8_t ToSrgb8(float linear) {
    linear = std::clamp(linear, 0.0f, 1.0f);
    const float s = linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(std::lround(s * 255.0f));
}

// scRGB (1.0 = 80 nits) to SDR: SDR white lands at 1.0, highlights roll off instead of clipping hard.
void TonemapToBgra8(const FrameImage& in, std::vector<uint8_t>& out) {
    out.resize(static_cast<size_t>(in.width) * in.height * 4);
    const float scale = 80.0f / std::max(80.0f, in.sdrWhiteNits);
    auto roll = [](float v) { return v <= 0.8f ? v : 0.8f + 0.2f * (1.0f - std::exp(-(v - 0.8f) / 0.2f)); };
    const uint16_t* src = reinterpret_cast<const uint16_t*>(in.pixels.data());
    for (size_t i = 0, n = static_cast<size_t>(in.width) * in.height; i < n; ++i) {
        const float r = roll(std::max(0.0f, HalfToFloat(src[i * 4 + 0]) * scale));
        const float g = roll(std::max(0.0f, HalfToFloat(src[i * 4 + 1]) * scale));
        const float b = roll(std::max(0.0f, HalfToFloat(src[i * 4 + 2]) * scale));
        out[i * 4 + 0] = ToSrgb8(b);
        out[i * 4 + 1] = ToSrgb8(g);
        out[i * 4 + 2] = ToSrgb8(r);
        out[i * 4 + 3] = 255;
    }
}

bool ReadBack(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, FrameImage& img) {
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) return false;
    ctx->CopyResource(staging.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    img.width = td.Width;
    img.height = td.Height;
    img.fp16 = td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const size_t row = static_cast<size_t>(td.Width) * (img.fp16 ? 8 : 4);
    img.pixels.resize(row * td.Height);
    for (UINT y = 0; y < td.Height; ++y)
        memcpy(img.pixels.data() + y * row, static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch, row);
    ctx->Unmap(staging.Get(), 0);
    return true;
}

} // namespace

bool SaveFrameImage(const FrameImage& img, const std::wstring& path, bool png, std::wstring& error) {
    std::vector<uint8_t> bgra;
    const std::vector<uint8_t>* px = &img.pixels;
    if (img.fp16) {
        TonemapToBgra8(img, bgra);
        px = &bgra;
    } else {   // captured desktops carry no meaningful alpha
        bgra = img.pixels;
        for (size_t i = 3; i < bgra.size(); i += 4) bgra[i] = 255;
        px = &bgra;
    }
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        error = trw(L"WIC no disponible", L"WIC unavailable");
        return false;
    }
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    HRESULT hr = wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg, nullptr, &enc);
    if (SUCCEEDED(hr)) hr = enc->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = enc->CreateNewFrame(&frame, &props);
    if (SUCCEEDED(hr) && !png && props) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_R4;
        v.fltVal = 0.95f;
        props->Write(1, &opt, &v);
    }
    if (SUCCEEDED(hr)) hr = frame->Initialize(props.Get());
    if (SUCCEEDED(hr)) hr = frame->SetSize(img.width, img.height);
    WICPixelFormatGUID fmt = png ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
    std::vector<uint8_t> bgr;
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&fmt);
    if (SUCCEEDED(hr)) {
        if (fmt == GUID_WICPixelFormat24bppBGR) {   // JPEG: drop alpha
            bgr.resize(static_cast<size_t>(img.width) * img.height * 3);
            for (size_t i = 0, n = static_cast<size_t>(img.width) * img.height; i < n; ++i) {
                bgr[i * 3 + 0] = (*px)[i * 4 + 0];
                bgr[i * 3 + 1] = (*px)[i * 4 + 1];
                bgr[i * 3 + 2] = (*px)[i * 4 + 2];
            }
            hr = frame->WritePixels(img.height, img.width * 3, static_cast<UINT>(bgr.size()), bgr.data());
        } else {
            hr = frame->WritePixels(img.height, img.width * 4, static_cast<UINT>(px->size()), const_cast<BYTE*>(px->data()));
        }
    }
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = enc->Commit();
    if (FAILED(hr)) {
        wchar_t b[64];
        swprintf(b, 64, L"image encoding failed 0x%08X", static_cast<unsigned>(hr));
        error = b;
        stream.Reset();
        DeleteFileW(path.c_str());
        return false;
    }
    return true;
}

std::wstring ScreenshotPath(const Settings& s) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[96];
    swprintf(name, 96, L"OpenREC_%04d%02d%02d_%02d%02d%02d_%03d%s", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
             st.wMilliseconds, s.screenshotPng ? L".png" : L".jpg");
    return s.ResolvedOutputDir() + L"\\" + name;
}

bool TakeScreenshot(const Settings& s, std::wstring& file, std::wstring& error) {
    // the display (or the display showing the window) and its GPU
    HWND hwnd = nullptr;
    uint32_t displayIndex = s.monitorIndex;
    if (s.captureMode == CaptureMode::Window) {
        hwnd = FindCaptureWindow(s.windowExe, s.windowTitle);
        if (!hwnd) {
            error = L"window not found";
            return false;
        }
        displayIndex = DisplayIndexForWindow(hwnd);
    }
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    UINT remaining = displayIndex;
    for (UINT a = 0; !output; ++a) {
        ComPtr<IDXGIAdapter1> ad;
        if (factory->EnumAdapters1(a, &ad) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> out;
            if (ad->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            if (remaining-- == 0) { adapter = ad; output = out; break; }
        }
    }
    if (!output) {
        error = L"display not found";
        return false;
    }
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, _countof(levels),
                                 D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
        error = trw(L"Falló el dispositivo D3D11", L"D3D11 device failed");
        return false;
    }
    DXGI_OUTPUT_DESC od{};
    output->GetDesc(&od);
    bool hdr = false;
    ComPtr<IDXGIOutput6> o6;
    if (SUCCEEDED(output.As(&o6))) {
        DXGI_OUTPUT_DESC1 d1{};
        o6->GetDesc1(&d1);
        hdr = d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    }
    std::wstring capErr;
    auto cap = hwnd ? CreateWindowCapture(dev.Get(), hwnd, hdr, capErr) : CreateDisplayCapture(dev.Get(), output.Get(), hdr, capErr, s.duplicationCapture);
    if (!cap) {
        error = capErr;
        return false;
    }
    // first image: display capture delivers it at once; window capture within a frame or two
    bool got = false, lost = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (!got && !lost && std::chrono::steady_clock::now() < deadline) {
        got = cap->Acquire(lost);
        if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    if (!got) {
        error = trw(L"la captura no dio ninguna imagen", L"no image from the capture");
        return false;
    }
    ID3D11Texture2D* frame = cap->Latest();
    ComPtr<ID3D11Texture2D> composite;
    if (s.cursor != CursorMode::Hide) {   // the pointer, as it is drawn in recordings
        D3D11_TEXTURE2D_DESC td{};
        frame->GetDesc(&td);
        td.BindFlags |= D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = 0;
        FrameDecorator dec;
        std::wstring decErr;
        if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &composite)) && dec.Init(dev.Get(), decErr)) {
            ctx->CopyResource(composite.Get(), frame);
            if (dec.Begin(composite.Get())) {
                POINT origin{od.DesktopCoordinates.left, od.DesktopCoordinates.top};
                if (hwnd) {
                    RECT wr{};
                    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) GetWindowRect(hwnd, &wr);
                    origin = POINT{wr.left, wr.top};
                }
                CursorPainter cursor;
                InputSnapshot in = InputMonitor::Active() ? InputMonitor::Snapshot(false, 0) : InputSnapshot{};
                cursor.Draw(dec, origin, s.cursor, s.clickEffect, &in);
                dec.End();
                frame = composite.Get();
            }
        }
    }
    FrameImage img;
    if (!ReadBack(dev.Get(), ctx.Get(), frame, img)) {
        error = trw(L"no se pudo leer la imagen de vuelta", L"could not read the image back");
        return false;
    }
    img.sdrWhiteNits = SdrWhiteNits(od.DeviceName);
    file = ScreenshotPath(s);
    return SaveFrameImage(img, file, s.screenshotPng, error);
}
