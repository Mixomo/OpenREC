// Shared parts of the game-capture test game (gc_testgame.cpp: D3D11 / D3D12, gc_testgame_vkgl.cpp:
// Vulkan / OpenGL).
#pragma once

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

struct Box { LONG l, t, r, b; float c[4]; };   // top-down pixel rectangle and its colour

// The frame: background, a bar moving 12 px per frame, and the frame number as 20 black/white squares
// (48 px, from x = 16, y = 16, bit 0 first) on a dark red strip.
inline std::vector<Box> Scene(uint64_t frame, UINT w, UINT h, bool pq) {
    const float on = pq ? 0.58f : 1.0f;   // PQ code for ~200 nits
    std::vector<Box> boxes;
    const float bg = 0.15f + 0.1f * static_cast<float>(std::sin(frame * 0.01));
    boxes.push_back({0, 0, static_cast<LONG>(w), static_cast<LONG>(h), {bg * 0.5f, bg * 0.6f, bg, 1}});
    const LONG x = static_cast<LONG>((frame * 12) % w);
    boxes.push_back({x, 0, std::min<LONG>(x + 40, static_cast<LONG>(w)), static_cast<LONG>(h), {on, on, on, 1}});
    boxes.push_back({8, 8, 8 + 20 * 48 + 16, 8 + 48 + 16, {0.5f * on, 0, 0, 1}});
    for (int i = 0; i < 20; ++i) {
        const float v = (frame >> i) & 1 ? on : 0.0f;
        boxes.push_back({16 + i * 48, 16, 16 + i * 48 + 48, 16 + 48, {v, v, v, 1}});
    }
    return boxes;
}

// Fixed-rate limiter on QPC: high-resolution timer, then a short spin.
class Limiter {
public:
    explicit Limiter(double fps) {
        QueryPerformanceFrequency(&freq_);
        QueryPerformanceCounter(&start_);
        period_ = freq_.QuadPart / fps;
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    ~Limiter() { if (timer_) CloseHandle(timer_); }
    void Wait(uint64_t frame) {
        const double due = start_.QuadPart + (frame + 1) * period_;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const double waitMs = (due - now.QuadPart) * 1000.0 / freq_.QuadPart;
        if (waitMs > 1.5 && timer_) {
            LARGE_INTEGER d;
            d.QuadPart = -static_cast<LONGLONG>((waitMs - 1.0) * 10000.0);
            SetWaitableTimer(timer_, &d, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer_, 1000);
        }
        do { QueryPerformanceCounter(&now); } while (now.QuadPart < due);
        if (now.QuadPart - due > 4 * period_) start_.QuadPart = static_cast<LONGLONG>(now.QuadPart - (frame + 1) * period_);   // hitch
    }

private:
    LARGE_INTEGER freq_{}, start_{};
    double period_ = 0;
    HANDLE timer_ = nullptr;
};

extern bool g_quit;
inline void PumpMessages() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

int RunVulkan(HWND hwnd, UINT w, UINT h, bool hdr, double fps, double seconds);
int RunOpenGL(HWND hwnd, UINT w, UINT h, bool msaa, bool hdr, double fps, double seconds);
int RunD3D9(HWND hwnd, UINT w, UINT h, bool ex, bool msaa, double fps, double seconds);
int RunD3D10(HWND hwnd, UINT w, UINT h, bool msaa, double fps, double seconds);
