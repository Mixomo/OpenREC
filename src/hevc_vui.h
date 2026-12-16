// Adds colour signalling (video_signal_type / colour_description in the VUI) to HEVC sequence
// parameter sets that lack it. NVENC writes it from the media type, but Intel Quick Sync and the
// Microsoft software encoder ignore every colour setting, and an HDR10 stream without
// "BT.2020 + PQ" in its SPS is shown washed out by most players.
#pragma once

#include <cstdint>
#include <vector>

struct HevcColour {
    uint8_t primaries = 1;   // ISO/IEC 23091-2 code points: 1 = BT.709, 9 = BT.2020
    uint8_t transfer = 1;    // 1 = BT.709, 16 = SMPTE ST 2084 (PQ)
    uint8_t matrix = 1;      // 1 = BT.709, 9 = BT.2020 non-constant luminance
};

// Rewrites every SPS NAL unit in an Annex-B buffer. Returns true when something was changed (then
// `out` holds the new buffer); false when no SPS needed patching or the SPS could not be parsed.
bool PatchHevcColour(const uint8_t* data, size_t size, const HevcColour& colour, std::vector<uint8_t>& out);
