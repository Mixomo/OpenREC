// Animated GIF export, written entirely by OpenRec (no external encoder):
//   1. the video is decoded by Media Foundation to NV12 / P010 (no video processor involved),
//   2. each GIF frame is converted to RGB and scaled with an area average in one step on the CPU
//      (BT.601 / 709 / 2020 matrices; HDR10 PQ sources are tone-mapped to SDR),
//   3. colours: median cut on a 15-bit histogram refined with k-means, either one palette for the
//      whole GIF (two passes over the video) or one per frame,
//   4. optional Floyd-Steinberg or ordered (Bayer) dithering,
//   5. between frames only the changed rectangle is stored and unchanged pixels are transparent
//      (with a tolerance, the "lossy" knob); identical frames just extend the previous delay,
//   6. LZW compression.
#pragma once

#include "export.h"

#include <atomic>
#include <string>

struct VideoProbe {
    bool ok = false;
    uint32_t width = 0, height = 0;   // displayed size
    double duration = 0;              // seconds, 0 = unknown
    double fps = 0;                   // the video's own frame rate, 0 = unknown
    bool hdr = false;                 // HDR10 (PQ)
    std::wstring error;
};

// Opens the video stream of `path` (Media Foundation must be started on this thread).
VideoProbe ProbeVideo(const std::wstring& path);

// GIF size for a video of srcW x srcH and the "height" option (0 = original; never larger than the video).
void GifOutputSize(uint32_t srcW, uint32_t srcH, uint32_t height, uint32_t& w, uint32_t& h);

// Number of GIF frames for `seconds` of video with these options (before identical frames are merged).
uint32_t GifFrameCount(const GifOptions& o, double seconds);

// Called by ExportMedia for ExportWhat::Gif. Writes "<input without extension>.gif".
ExportResult ExportGif(const ExportRequest& req, std::atomic<float>* progress);
