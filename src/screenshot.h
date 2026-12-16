// Single-frame screenshots (PNG or JPEG through WIC).
#pragma once

#include "config.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

// A frame read back from the GPU: BGRA8, or FP16 scRGB (HDR desktop) that is tone-mapped to sRGB.
struct FrameImage {
    uint32_t width = 0, height = 0;
    bool fp16 = false;
    float sdrWhiteNits = 240;          // FP16 only: what Windows maps SDR white to
    std::vector<uint8_t> pixels;       // tightly packed rows
};

// Writes the image; returns false with `error` set on failure.
bool SaveFrameImage(const FrameImage& img, const std::wstring& path, bool png, std::wstring& error);
// "<dir>\OpenREC_YYYYMMDD_hhmmss_mmm.png"
std::wstring ScreenshotPath(const Settings& s);
// Takes a screenshot without a recording running: captures the configured display or window once,
// draws the pointer as configured, saves it. Returns the file or an error message in `error`.
bool TakeScreenshot(const Settings& s, std::wstring& file, std::wstring& error);
