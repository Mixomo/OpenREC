// Export / extract from a recorded file (any MP4, M4A, MPG, TS, ... Media Foundation can read):
//   - every audio track to its own audio file (WAV, FLAC, M4A AAC/ALAC, MP3, AC-3 Dolby Digital):
//     the mix and each stem (per-source track) separately; AC-3 holds up to 5.1, so 7.1 tracks are
//     folded to 5.1 for that format only,
//   - every channel of every audio track to its own mono WAV (L, R, C, LFE, ...),
//   - the video alone, without re-encoding (the compressed stream is copied as is),
//   - the video copied as is with every audio track converted to AC-3 (always MP4),
//   - an animated GIF of the video (or a part of it), see gif.h.
#pragma once

#include "ac3.h"
#include "config.h"

#include <atomic>
#include <string>
#include <vector>

enum class ExportWhat { AudioTracks, AudioChannels, VideoOnly, VideoWithAc3, Gif };

struct ExportRequest {
    std::wstring input;
    ExportWhat what = ExportWhat::AudioTracks;
    GifOptions gif;                             // Gif only (see gif.h)
    double gifStart = 0, gifLength = 0;         // seconds of the video; length 0 = to the end
    AudioFileFormat format = AudioFileFormat::WAV;   // AudioTracks only
    uint32_t aacKbps = 192;
    uint32_t ac3Kbps = 0;                       // 0 = by layout (192 stereo, 448 for 5.1)
    Ac3Backend ac3Backend = Ac3Backend::Auto;   // Windows first, then Aften
};

struct ExportResult {
    bool ok = false;
    std::vector<std::wstring> files;
    std::wstring error;
    std::wstring note;   // e.g. the AC-3 encoder used, or a 7.1 -> 5.1 fold
};

// Runs synchronously (call it from a worker thread with COM and Media Foundation started).
// `progress` (optional) goes from 0 to 1.
ExportResult ExportMedia(const ExportRequest& req, std::atomic<float>* progress = nullptr);
