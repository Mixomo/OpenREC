// Live numbers for the metrics overlay.
//   Frame rate: "Present" events of the target application, read from ETW in real time (the same
//   events PresentMon uses; needs administrator or membership of "Performance Log Users"):
//   the graphics kernel's (Microsoft-Windows-DxgKrnl, every API: D3D, Vulkan, OpenGL, and frames
//   a driver generates) and DXGI / Direct3D 9's. Whichever counts more frames for the process wins.
//   ETW buffers are flushed every few milliseconds so the panel follows the game without lag.
//   When ETW is not allowed, the rate at which the captured content changes is used instead,
//   which is capped at the display refresh rate.
//   Sensors: see sensors.h.
#pragma once

#include "sensors.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct FrameMetrics {
    bool valid = false;
    bool fromApp = false;        // true: application presents (ETW); false: captured content changes
    std::wstring app;
    std::wstring api;            // graphics API and architecture of the app, e.g. "D3D12 x64" (best guess)
    float fps = 0;              // last second
    float frameMs = 0;           // average frame time over the last second
    float avgFps = 0, minFps = 0, maxFps = 0;   // since the session started (per-second samples)
    float low1 = 0, low01 = 0;   // 1 % and 0.1 % low FPS over the last 60 s
    std::vector<float> history;  // recent frame times (ms), oldest first
    std::wstring source;         // where the numbers come from, when neither ETW nor the capture (comparison outputs)
};

struct OverlayData {
    FrameMetrics frames;
    SensorSnapshot sensors;
};

class Telemetry {
public:
    Telemetry();
    ~Telemetry();

    void Start();
    void Stop();
    bool Running() const { return running_; }

    void SetGpu(uint64_t luid, const std::wstring& name, uint32_t vendorId, uint64_t vramBytes);
    // Application whose frame rate is shown; 0 = the foreground window's application.
    void SetTarget(DWORD pid);
    // Content-change timestamps from the capture (100 ns QPC units), used when ETW has no data.
    void PushCaptureFrames(const std::vector<int64_t>& times);
    void ResetSession();
    OverlayData Snapshot();
    std::wstring EtwStatus();    // empty when the ETW session runs

private:
    struct Etw;
    void Loop();
    void OnPresent(DWORD pid, int64_t t100ns, bool kernel);
    FrameMetrics Compute(DWORD pid, int64_t now);

    std::thread thread_;
    std::atomic<bool> stop_{false}, running_{false};
    std::mutex mutex_;
    struct Presents { std::deque<int64_t> api, kernel; };   // DXGI / D3D9 events, DxgKrnl events
    std::map<DWORD, Presents> presents_;   // per process, last ~60 s
    std::deque<int64_t> captureTimes_;
    std::atomic<DWORD> target_{0};
    // session statistics
    DWORD sessionPid_ = 0;
    bool sessionFromApp_ = false;
    std::vector<float> perSecond_;
    int64_t lastSecond_ = 0;
    int64_t lastLows_ = 0;           // 1 % / 0.1 % lows need a sort of 60 s: refreshed 4 times a second
    float low1_ = 0, low01_ = 0;
    DWORD exePid_ = 0;               // exe name of the measured process, looked up once
    std::wstring exeName_;
    OverlayData snapshot_;
    SensorReader sensors_;
    Etw* etw_ = nullptr;
    std::wstring etwStatus_;
    DWORD apiPid_ = 0;
    std::wstring api_;
    int64_t apiTime_ = 0;
};
