// Helpers for Annex-B (start-code delimited) H.264 / HEVC access units.
#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>
#include <vector>

// Parameter sets (H.264 SPS/PPS, HEVC VPS/SPS/PPS) from the first Annex-B access unit, for the MP4
// sample description (MF_MT_MPEG_SEQUENCE_HEADER) when nothing else provides it.
std::vector<uint8_t> ExtractParameterSets(const uint8_t* d, size_t n, VideoCodec codec);

// True when the access unit holds a random-access picture (H.264 IDR, HEVC IRAP).
bool IsRandomAccess(const uint8_t* d, size_t n, VideoCodec codec);
