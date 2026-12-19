// Recording pipeline:
//   capture: DXGI Desktop Duplication (one display, everything composited on it) or
//            Windows.Graphics.Capture (one window, even when covered); FP16 scRGB on HDR displays
//   -> optional metrics panel burned in with Direct2D
//   -> D3D11 Video Processor (letterbox / downscale only, colour conversion to NV12 / P010)
//   -> the chosen encoder MFT (NVENC / AMF / Quick Sync / software), fed with
//        zero-copy D3D11 surfaces (encoder on the capture GPU),
//        a CPU bridge (encoder on another GPU), or system memory (software encoders)
//   -> MP4 (Media Foundation sink writer, passthrough video + AAC/FLAC/ALAC audio from the mixer).
#pragma once

#include <windows.h>
#include <d3d11.h>

#include "config.h"
#include "hw_caps.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct IMFSample;
class AudioMixer;
class Telemetry;

struct DisplayInfo {
    std::wstring name;
    uint32_t width = 0, height = 0;
    uint32_t refreshHz = 0;      // current refresh rate
    RECT rect{};                 // desktop coordinates
    bool hdr = false;            // HDR currently enabled (PQ / BT.2020 output)
    bool hdrCapable = false;     // panel reports >= 400 nits peak
    float maxLuminance = 0;
    uint64_t adapterLuid = 0;
    std::wstring adapterName;
    uint32_t adapterVendor = 0;
    uint64_t adapterVram = 0;
};

std::vector<DisplayInfo> ListDisplays();
// Index into ListDisplays() of the display showing most of `hwnd` (0 when unknown).
uint32_t DisplayIndexForWindow(HWND hwnd);

enum class FeedPath { ZeroCopy, CrossAdapter, SystemMemory };
const wchar_t* ToString(FeedPath p);

struct RecorderStats {
    uint64_t framesEncoded = 0;     // frames handed to the encoder
    uint64_t framesMuxed = 0;       // compressed frames written to the file
    uint64_t framesDropped = 0;     // timeline slots skipped (late) or no free surface
    double avgFrameMs = 0;          // average capture+convert+submit time per frame
    double maxFrameMs = 0;
    std::wstring encoder;           // encoder friendly name
    std::wstring source;            // "Display 1" / window title
    FeedPath path = FeedPath::SystemMemory;
    uint32_t width = 0, height = 0;
    double fps = 0;
    bool tenBit = false, hdr10 = false;
    uint32_t audioChannels = 0;
    double seconds = 0;             // recorded (unpaused) time
    double syncedHz = 0;            // frames taken in step with the display at this refresh rate (0 = own timer)
    bool variableFps = false;       // each frame stamped with when it was presented (fps = the maximum)
};

// Picks the encoder for the settings; nullptr with `error` set when none fits.
const EncoderInfo* ChooseEncoder(const Settings& s, const HwCaps& hw, uint64_t captureLuid, std::wstring& error);

class Recorder {
public:
    Recorder();
    ~Recorder();

    // telemetry (optional): receives the capture's frame times; required for the burned-in panel.
    bool Start(const Settings& settings, const HwCaps& hw, Telemetry* telemetry, std::wstring& error);
    void Stop();
    void SetPaused(bool paused);

    bool IsRecording() const { return running_; }
    bool HasSession() const { return pipe_ != nullptr; }   // started and not yet finalised
    bool IsPaused() const { return paused_; }
    RecorderStats Stats();
    std::wstring CurrentFile();
    std::wstring LastStatus();
    // Live mixer of the running recording (meters, gain changes); nullptr when not recording.
    AudioMixer* Mixer();
    HWND CaptureWindow() const { return captureHwnd_; }   // window being recorded, or nullptr
    DWORD TargetPid() const { return targetPid_; }
    // How the window is captured when "Game capture" is on (hook in use, or why WGC is used instead).
    std::wstring CaptureNote() { std::lock_guard<std::mutex> lock(mutex_); return captureNote_; }
    // Overlay look, cursor mode and burn-in switches can change while recording.
    void SetLiveSettings(const Settings& s);
    // Saves the next recorded frame (with everything drawn into the video) as PNG / JPEG.
    void RequestScreenshot() { shotRequested_ = true; }
    std::wstring TakeScreenshotResult();   // path or error of the last screenshot, once

    bool forceHdrOutput = false;     // test hook: HDR10 output even from an SDR desktop
    bool forceFp16Capture = false;   // test hook: FP16 scRGB capture (the HDR-desktop path) on SDR

private:
    struct Pipeline;
    struct SideOut;   // frame rate comparison in separate files: an output other than the main one
    void Worker();
    void AudioWorker();
    bool StartAudioOnly(const Settings& s, std::wstring& error);
    // at: the frame time in 100 ns (variable frame rate); -1 = index / fps.
    bool SubmitFrame(uint64_t index, SideOut* side = nullptr, LONGLONG at = -1);
    HRESULT OnEncoded(IMFSample* sample);
    HRESULT WriteMainVideo(IMFSample* sample);
    HRESULT WriteSideVideo(SideOut& o, IMFSample* sample);
    HRESULT OnSideEncoded(SideOut& o, IMFSample* sample);
    HRESULT CreateMuxer(IMFSample* first);
    HRESULT AddAudioTracks(void* writer, bool videoFile);   // IMFSinkWriter*
    void WriteAudioUpTo(uint64_t videoIndex);
    void WriteAudioFrames(size_t frames);
    void Decorate(ID3D11Texture2D*& frame, int output = -1);   // output: comparison in separate files
    void SaveScreenshot(ID3D11Texture2D* frame);
    void SetStatus(const std::wstring& s);
    void ConvertJobs(std::vector<std::pair<std::wstring, std::wstring>> jobs, Settings fs);

    std::unique_ptr<Pipeline> pipe_;
    std::thread thread_;
    std::thread convert_;        // ffmpeg conversion of the MP4 written by the last recording (remux.h)
    Settings finalSettings_;     // what the user chose: the container and audio the file ends up with
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    std::mutex mutex_;
    std::wstring file_, status_;
    RecorderStats stats_;
    Settings settings_;
    std::mutex liveMutex_;
    Settings live_;                  // latest look / switches from the GUI
    std::atomic<uint32_t> liveVersion_{0};
    std::atomic<bool> shotRequested_{false};
    std::wstring shotResult_;
    Telemetry* telemetry_ = nullptr;
    HWND captureHwnd_ = nullptr;
    DWORD targetPid_ = 0;
    std::wstring captureNote_;
};
