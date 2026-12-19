#include "i18n.h"
#include "capture.h"

#include <dwmapi.h>
#include <inspectable.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;

// ---- helpers ---------------------------------------------------------------------------------------

std::vector<int64_t> CaptureSource::TakeFrameTimes() {
    std::lock_guard<std::mutex> lock(timesMutex_);
    std::vector<int64_t> r;
    r.swap(times_);
    return r;
}

void CaptureSource::PushFrameTime(int64_t qpc) {
    std::lock_guard<std::mutex> lock(timesMutex_);
    if (times_.size() < 4096) times_.push_back(qpc);
}

bool CaptureSource::EnsureLatest(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt) {
    if (latest_) return true;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &latest_))) return false;
    width_ = w;
    height_ = h;
    fp16_ = fmt == DXGI_FORMAT_R16G16B16A16_FLOAT;
    return true;
}

namespace {

std::wstring ExeName(DWORD pid) {
    std::wstring exe;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, path, &n)) {
            exe = path;
            exe = exe.substr(exe.find_last_of(L'\\') + 1);
        }
        CloseHandle(h);
    }
    return exe;
}

bool Capturable(HWND hwnd) {
    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) || GetAncestor(hwnd, GA_ROOT) != hwnd) return false;
    if (GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return false;
    if (GetWindowTextLengthW(hwnd) == 0) return false;
    DWORD cloaked = 0;   // UWP apps on other virtual desktops, suspended Store apps
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return false;
    RECT r{};
    GetClientRect(hwnd, &r);
    return r.right - r.left >= 16 && r.bottom - r.top >= 16;
}

// ---- Desktop Duplication ----------------------------------------------------------------------------

class DisplayCapture : public CaptureSource {
public:
    bool Init(ID3D11Device* dev, IDXGIOutput* output, bool fp16, std::wstring& error) {
        dev_ = dev;
        dev->GetImmediateContext(&ctx_);
        HRESULT hr = E_FAIL;
        ComPtr<IDXGIOutput5> out5;
        if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&out5)))) {
            // DuplicateOutput1 returns FP16 whenever it is listed first, even on SDR: ask for it only in HDR mode.
            const DXGI_FORMAT hdrFormats[] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM};
            const DXGI_FORMAT sdrFormats[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
            hr = fp16 ? out5->DuplicateOutput1(dev, 0, _countof(hdrFormats), hdrFormats, &dup_)
                      : out5->DuplicateOutput1(dev, 0, _countof(sdrFormats), sdrFormats, &dup_);
        }
        if (!dup_) {
            ComPtr<IDXGIOutput1> out1;
            if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&out1)))) hr = out1->DuplicateOutput(dev, &dup_);
        }
        if (FAILED(hr) || !dup_) {
            wchar_t b[16];
            swprintf(b, 16, L"0x%08X", static_cast<unsigned>(hr));
            error = trw(L"Falló la duplicación del escritorio ", L"Desktop duplication failed ") + std::wstring(b) + trw(L" (otra captura puede estar usando esta pantalla)", L" (another capture may own this display)");
            return false;
        }
        bool lost = false;
        for (int i = 0; i < 30 && !latest_; ++i) Grab(100, lost);
        if (!latest_) { error = trw(L"No se recibió imagen del escritorio", L"No desktop image received"); return false; }
        return true;
    }

    bool Acquire(bool& lost) override { return Grab(0, lost); }

private:
    bool Grab(UINT timeoutMs, bool& lost) {
        ComPtr<IDXGIResource> res;
        DXGI_OUTDUPL_FRAME_INFO info{};
        HRESULT hr = dup_->AcquireNextFrame(timeoutMs, &info, &res);
        if (hr == DXGI_ERROR_ACCESS_LOST) { lost = true; return false; }
        if (FAILED(hr)) return false;   // DXGI_ERROR_WAIT_TIMEOUT: nothing new
        bool copied = false;
        if (res && info.LastPresentTime.QuadPart != 0) {   // pointer-only updates carry no image
            ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(res.As(&tex))) {
                D3D11_TEXTURE2D_DESC td{};
                tex->GetDesc(&td);
                if (EnsureLatest(dev_.Get(), td.Width, td.Height, td.Format)) {
                    ctx_->CopyResource(latest_.Get(), tex.Get());
                    copied = true;
                    LARGE_INTEGER f;
                    QueryPerformanceFrequency(&f);
                    latestTime_ = static_cast<int64_t>(info.LastPresentTime.QuadPart * (10'000'000.0 / f.QuadPart));
                    PushFrameTime(latestTime_);
                }
            }
        }
        dup_->ReleaseFrame();
        return copied;
    }

    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IDXGIOutputDuplication> dup_;
};

// ---- Windows.Graphics.Capture --------------------------------------------------------------------

class WindowCapture : public CaptureSource {
public:
    ~WindowCapture() override {
        arrived_.revoke();
        closed_.revoke();
        try {
            if (session_) session_.Close();
            if (pool_) pool_.Close();
        } catch (...) {}
    }

    bool Init(ID3D11Device* dev, HWND hwnd, bool fp16, std::wstring& error) {
        try {
            GetWindowThreadProcessId(hwnd, &pid_);
            auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            winrt::check_hresult(interop->CreateForWindow(hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item_)));
        } catch (const winrt::hresult_error& e) {
            error = trw(L"La captura de ventana falló: ", L"Window capture failed: ") + std::wstring(e.message());
            return false;
        }
        return Start(dev, fp16, error);
    }

    // A whole display through Windows.Graphics.Capture. Unlike Desktop Duplication it leaves other
    // tools that trace presents over ETW (PresentMon) working, and its frames arrive at a steady point
    // of each refresh, so the display-locked pacing applies. Waits for the first image, like
    // Desktop Duplication delivers one at once.
    bool InitMonitor(ID3D11Device* dev, HMONITOR monitor, bool fp16, std::wstring& error) {
        try {
            auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            winrt::check_hresult(interop->CreateForMonitor(monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item_)));
        } catch (const winrt::hresult_error& e) {
            error = trw(L"La captura de pantalla falló: ", L"Display capture failed: ") + std::wstring(e.message());
            return false;
        }
        if (!Start(dev, fp16, error)) return false;
        bool lost = false;
        for (int i = 0; i < 100 && !lost; ++i) {
            if (Acquire(lost)) return true;
            Sleep(10);
        }
        error = trw(L"No se recibió imagen del escritorio", L"No desktop image received");
        return false;
    }

    bool Wgc() const override { return true; }

private:
    bool Start(ID3D11Device* dev, bool fp16, std::wstring& error) {
        try {
            dev_ = dev;
            dev->GetImmediateContext(&ctx_);
            ComPtr<IDXGIDevice> dxgi;
            dev->QueryInterface(IID_PPV_ARGS(&dxgi));
            winrt::com_ptr<::IInspectable> insp;
            winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), insp.put()));
            device_ = insp.as<wgd::Direct3D11::IDirect3DDevice>();

            format_ = fp16 ? wgd::DirectXPixelFormat::R16G16B16A16Float : wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized;
            size_ = item_.Size();
            const UINT w = std::max<UINT>(2, static_cast<UINT>(size_.Width)) & ~1u;
            const UINT h = std::max<UINT>(2, static_cast<UINT>(size_.Height)) & ~1u;
            if (!EnsureLatest(dev, w, h, fp16 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM)) {
                error = trw(L"No se pudo crear la textura de captura de ventana", L"Could not create the window capture texture");
                return false;
            }
            dev->CreateRenderTargetView(latest_.Get(), nullptr, &rtv_);
            const float black[4] = {0, 0, 0, 1};
            ctx_->ClearRenderTargetView(rtv_.Get(), black);

            pool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(device_, format_, 3, size_);
            session_ = pool_.CreateCaptureSession(item_);
            try { session_.IsCursorCaptureEnabled(false); } catch (...) {}   // OpenRec draws the pointer itself (cursor.cpp)
            try { session_.IsBorderRequired(false); } catch (...) {}   // Windows 11: no yellow border
            // Windows 11 24H2+: without this, frames come at most 60 times a second (and not always the
            // newest one shown), whatever the display's refresh rate. 1 ms = every composed frame.
            try { session_.MinUpdateInterval(std::chrono::milliseconds(1)); } catch (...) {}
            arrived_ = pool_.FrameArrived(winrt::auto_revoke, [this](const wgc::Direct3D11CaptureFramePool& sender, auto&&) { OnFrame(sender); });
            closed_ = item_.Closed(winrt::auto_revoke, [this](auto&&, auto&&) { closedFlag_ = true; });
            session_.StartCapture();
        } catch (const winrt::hresult_error& e) {
            error = trw(L"La captura falló: ", L"Capture failed: ") + std::wstring(e.message());
            return false;
        }
        return true;
    }

public:
    bool Acquire(bool& lost) override {
        if (closedFlag_) { lost = true; return false; }
        wgc::Direct3D11CaptureFrame frame{nullptr};
        {
            std::lock_guard<std::mutex> lock(frameMutex_);
            frame = std::move(pending_);
            pending_ = nullptr;
        }
        if (!frame) return false;
        try {
            auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            ComPtr<ID3D11Texture2D> tex;
            winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(&tex)));
            const auto cs = frame.ContentSize();
            if (cs.Width != lastContent_.Width || cs.Height != lastContent_.Height) {
                const float black[4] = {0, 0, 0, 1};   // window resized: no stale pixels around the new image
                ctx_->ClearRenderTargetView(rtv_.Get(), black);
                lastContent_ = cs;
            }
            D3D11_TEXTURE2D_DESC td{};
            tex->GetDesc(&td);
            const UINT w = std::min({static_cast<UINT>(cs.Width), td.Width, width_});
            const UINT h = std::min({static_cast<UINT>(cs.Height), td.Height, height_});
            D3D11_BOX box{0, 0, 0, w, h, 1};
            ctx_->CopySubresourceRegion(latest_.Get(), 0, 0, 0, 0, tex.Get(), 0, &box);
            latestTime_ = frame.SystemRelativeTime().count();   // QPC-based, 100 ns units
            frame.Close();
        } catch (...) {
            return false;
        }
        return true;
    }

private:
    void OnFrame(const wgc::Direct3D11CaptureFramePool& sender) {
        auto frame = sender.TryGetNextFrame();
        if (!frame) return;
        PushFrameTime(frame.SystemRelativeTime().count());   // QPC-based, 100 ns units
        const auto cs = frame.ContentSize();
        if (cs.Width != size_.Width || cs.Height != size_.Height) {
            size_ = cs;
            try { sender.Recreate(device_, format_, 3, size_); } catch (...) {}
        }
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (pending_) pending_.Close();   // keep only the newest; the pool gets its buffer back
        pending_ = std::move(frame);
    }

    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    wgc::GraphicsCaptureItem item_{nullptr};
    wgd::Direct3D11::IDirect3DDevice device_{nullptr};
    wgc::Direct3D11CaptureFramePool pool_{nullptr};
    wgc::GraphicsCaptureSession session_{nullptr};
    wgd::DirectXPixelFormat format_{};
    winrt::Windows::Graphics::SizeInt32 size_{}, lastContent_{};
    wgc::Direct3D11CaptureFramePool::FrameArrived_revoker arrived_;
    wgc::GraphicsCaptureItem::Closed_revoker closed_;
    std::mutex frameMutex_;
    wgc::Direct3D11CaptureFrame pending_{nullptr};
    std::atomic<bool> closedFlag_{false};
};

} // namespace

std::vector<CaptureWindowInfo> ListCaptureWindows() {
    std::vector<CaptureWindowInfo> out;
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto& list = *reinterpret_cast<std::vector<CaptureWindowInfo>*>(lp);
        if (!Capturable(hwnd)) return TRUE;
        CaptureWindowInfo w;
        w.hwnd = hwnd;
        GetWindowThreadProcessId(hwnd, &w.pid);
        if (w.pid == GetCurrentProcessId()) return TRUE;
        wchar_t title[512];
        GetWindowTextW(hwnd, title, 512);
        w.title = title;
        w.exe = ExeName(w.pid);
        if (_wcsicmp(w.exe.c_str(), L"TextInputHost.exe") == 0) return TRUE;
        list.push_back(w);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    return out;   // EnumWindows walks the Z order: most recently used first
}

HWND FindCaptureWindow(const std::wstring& exe, const std::wstring& title) {
    const auto list = ListCaptureWindows();
    for (const auto& w : list)
        if (_wcsicmp(w.exe.c_str(), exe.c_str()) == 0 && w.title == title) return w.hwnd;
    if (!exe.empty())
        for (const auto& w : list)
            if (_wcsicmp(w.exe.c_str(), exe.c_str()) == 0) return w.hwnd;
    if (!title.empty())
        for (const auto& w : list)
            if (w.title == title) return w.hwnd;
    return nullptr;
}

bool WindowCaptureSupported() {
    try { return wgc::GraphicsCaptureSession::IsSupported(); } catch (...) { return false; }
}

bool DisplayWgcSupported() {
    // Needs the borderless session (Windows 11) and MinUpdateInterval (24H2: otherwise frames are
    // capped at 60 per second).
    try {
        using winrt::Windows::Foundation::Metadata::ApiInformation;
        return WindowCaptureSupported() &&
               ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired") &&
               ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession", L"MinUpdateInterval");
    } catch (...) {
        return false;
    }
}

std::unique_ptr<CaptureSource> CreateDisplayCapture(ID3D11Device* dev, IDXGIOutput* output, bool fp16, std::wstring& error, bool duplication) {
    if (!duplication && DisplayWgcSupported()) {
        DXGI_OUTPUT_DESC od{};
        output->GetDesc(&od);
        auto w = std::make_unique<WindowCapture>();
        std::wstring wgcErr;
        if (w->InitMonitor(dev, od.Monitor, fp16, wgcErr)) return w;
        // fall back to Desktop Duplication below
    }
    auto c = std::make_unique<DisplayCapture>();
    if (!c->Init(dev, output, fp16, error)) return nullptr;
    return c;
}

std::unique_ptr<CaptureSource> CreateWindowCapture(ID3D11Device* dev, HWND hwnd, bool fp16, std::wstring& error) {
    if (!WindowCaptureSupported()) { error = trw(L"La captura de ventana necesita Windows 10 1903 o posterior", L"Window capture needs Windows 10 1903 or later"); return nullptr; }
    if (!IsWindow(hwnd)) { error = trw(L"La ventana a capturar ya no existe", L"The window to capture is gone"); return nullptr; }
    if (IsIconic(hwnd)) { error = trw(L"La ventana está minimizada; restáurala antes de grabar", L"The window is minimised; restore it before recording"); return nullptr; }
    auto c = std::make_unique<WindowCapture>();
    if (!c->Init(dev, hwnd, fp16, error)) return nullptr;
    return c;
}
