// Minimal MPEG-2 systems reader for the video stream (H.264 or HEVC) of a .ts / .mpg file:
//   - Program Stream (what Media Foundation's "MPEG-2" sink writes: OpenRec's .mpg, and the .ts files
//     of older versions):
//     the 0xE0 video PES packets; an access unit may span several PES, only the first has a PTS,
//   - Transport Stream: PAT -> PMT -> the PES packets of the first H.264 / HEVC PID.
// Windows' own MPEG-2 source only hands out the unframed elementary stream (8 KB chunks without
// timestamps), which no sink can mux, so copying the video out of these files needs this.
#pragma once

#include "config.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct MpegVideoFrame {
    std::vector<uint8_t> data;   // Annex-B access unit
    int64_t time = 0;            // 100 ns, from the first frame's PTS
    bool key = false;            // random-access picture
};

class MpegVideoReader {
public:
    ~MpegVideoReader();
    // False (with `error`) when the file is neither PS nor TS or holds no H.264/HEVC video.
    bool Open(const std::wstring& path, std::wstring& error);
    // The next access unit; false at the end of the file.
    bool Next(MpegVideoFrame& frame);
    VideoCodec Codec() const { return codec_; }

private:
    // One video PES payload (with its PTS, -1 = none); false at the end of the file.
    bool NextPes(std::vector<uint8_t>& payload, int64_t& pts);
    bool NextPesPs(std::vector<uint8_t>& payload, int64_t& pts);
    bool NextPesTs(std::vector<uint8_t>& payload, int64_t& pts);
    bool FindTsVideoPid();

    FILE* file_ = nullptr;
    bool ts_ = false;
    uint16_t videoPid_ = 0x1FFF;
    VideoCodec codec_ = VideoCodec::HEVC;
    bool codecKnown_ = false;
    // access unit being assembled
    std::vector<uint8_t> au_;
    int64_t auPts_ = -1;
    bool haveAu_ = false;
    // TS: the PES being assembled
    std::vector<uint8_t> tsPes_;
    bool tsHavePes_ = false;
    int64_t firstPts_ = -1, lastPts_ = 0;
};
