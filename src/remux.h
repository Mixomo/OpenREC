// ffmpeg post-processing: the containers and audio formats Media Foundation cannot write (MKV, MOV, AVI,
// WebM; MP3 audio). The recording goes to a plain MP4 first, and ffmpeg.exe (shipped next to OpenREC.exe)
// converts it when the recording stops.
#pragma once

#include "config.h"

#include <string>
#include <vector>

// ffmpeg.exe next to OpenREC.exe.
std::wstring FfmpegPath();
bool FfmpegAvailable();

// True when the recording needs ffmpeg after it is written as MP4 (another container, or MP3 audio).
bool NeedsFfmpeg(const Settings& s);

// The file name of a converted output: `stem` + the extension of container `c`, given the MP4 it came from.
std::wstring ConvertedName(const std::wstring& mp4Path, Container c);

// Runs ffmpeg with `args` (no program name), hidden, and waits. False: `err` says why (exit code).
bool RunFfmpeg(const std::wstring& args, std::wstring& err);
// The text ffmpeg writes to its error output for `args` (its stream list for "-i file").
std::string FfmpegStderr(const std::wstring& args);
// What ffmpeg reports for a media file (audio-only and video files alike).
struct MediaInfo {
    bool ok = false;          // the file was read and has a duration
    double duration = 0;      // seconds
    bool hasVideo = false;    // a real video stream (cover art does not count)
    bool hasAudio = false;
    int width = 0, height = 0;   // the video's own size
    double fps = 0;              // the video's own frame rate (0 = unknown)
};
MediaInfo ProbeMedia(const std::wstring& path);

// Peak level (0..1) of the first audio track, in `bins` slices over `duration` seconds, for drawing a
// waveform. Read from ffmpeg's output pipe, so the audio is never stored. Empty when it fails.
std::vector<float> AudioPeaks(const std::wstring& path, double duration, size_t bins);

// Converts `in` (an MP4 written by Media Foundation) to `out`, in the container `c` with the audio codec `a`
// (`kbps`: the AAC or MP3 or Opus bitrate). Runs ffmpeg hidden and waits for it. On failure `err` says why.
bool ConvertWithFfmpeg(const std::wstring& in, const std::wstring& out, Container c, VideoCodec codec, AudioCodec a,
                       uint32_t kbps, bool faststart, std::wstring& err);
