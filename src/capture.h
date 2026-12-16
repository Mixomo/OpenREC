// Capture sources. Both copy the newest image into a fixed-size texture (`Latest()`) owned by the
// source, in BGRA8 or, when the display is in HDR mode, FP16 scRGB.
//   Display: DXGI Desktop Duplication of one monitor (everything composited on it).
//   Window:  Windows.Graphics.Capture of one top-level window. Works when the window is covered
//            by others, excludes everything else on screen, keeps in-game overlays (RTSS, Steam,
//            FrameView) because they are part of the window's swap chain.
#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct CaptureWindowInfo {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::wstring title, exe;
};

// Visible, capturable top-level windows (OpenRec's own windows excluded), most recently used first.
std::vector<CaptureWindowInfo> ListCaptureWindows();
// Finds the window again from saved settings: exact exe + title, then exe only, then title only.
HWND FindCaptureWindow(const std::wstring& exe, const std::wstring& title);
bool WindowCaptureSupported();

class CaptureSource {
public:
    virtual ~CaptureSource() = default;
    // Copies the newest image into Latest(). Returns true when it changed. `lost` = the source is
    // gone (window closed, display mode change, secure desktop) and recording must stop.
    virtual bool Acquire(bool& lost) = 0;
    // Windows.Graphics.Capture (window or display) rather than Desktop Duplication.
    virtual bool Wgc() const { return false; }
    // Game capture: auto-reset event set at every Present of the game (frames are paced on it).
    virtual HANDLE FrameEvent() const { return nullptr; }
    virtual std::wstring Describe() const { return L""; }
    // Why Acquire reported `lost`, when the source knows better than "window closed".
    virtual std::wstring LostReason() const { return L""; }
    ID3D11Texture2D* Latest() const { return latest_.Get(); }
    UINT Width() const { return width_; }
    UINT Height() const { return height_; }
    bool Fp16() const { return fp16_; }
    DWORD TargetPid() const { return pid_; }          // window owner (0 for display capture)
    // When the image in Latest() was presented: QPC time in 100 ns units (0 = unknown). Variable frame rate
    // recordings stamp each frame with it.
    int64_t LatestTime() const { return latestTime_; }
    // Timestamps (QPC time in 100 ns units) of content updates since the previous call (frame-rate fallback).
    std::vector<int64_t> TakeFrameTimes();

protected:
    void PushFrameTime(int64_t qpc);
    bool EnsureLatest(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt);

    Microsoft::WRL::ComPtr<ID3D11Texture2D> latest_;
    UINT width_ = 0, height_ = 0;
    bool fp16_ = false;
    DWORD pid_ = 0;
    int64_t latestTime_ = 0;
    std::mutex timesMutex_;
    std::vector<int64_t> times_;
};

// fp16: request the scRGB desktop (only meaningful when the display is in HDR mode).
// Windows.Graphics.Capture when the system supports it borderless and uncapped (Windows 11 24H2),
// otherwise (or with `duplication`) DXGI Desktop Duplication.
std::unique_ptr<CaptureSource> CreateDisplayCapture(ID3D11Device* dev, IDXGIOutput* output, bool fp16, std::wstring& error,
                                                    bool duplication = false);
bool DisplayWgcSupported();
std::unique_ptr<CaptureSource> CreateWindowCapture(ID3D11Device* dev, HWND hwnd, bool fp16, std::wstring& error);
