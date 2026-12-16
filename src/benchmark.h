// Quick hardware benchmark (first start, or on demand from Hardware): measures how many frames per
// second every working encoder really sustains at the recorded display's resolution, plus the
// CPU's audio-mixing throughput, and derives recommended recording settings from it.
#pragma once

#include "audio.h"
#include "config.h"
#include "cpu_tune.h"
#include "recorder.h"

#include <atomic>
#include <string>
#include <vector>

struct EncoderBenchResult {
    std::wstring key;              // EncoderInfo::Key()
    std::wstring name;
    VideoCodec codec = VideoCodec::H264;
    bool hardware = false, zeroCopy = false, tenBit = false;
    uint32_t width = 0, height = 0;
    double fps = 0;                // sustained frames per second at width x height
    std::wstring error;
};

struct Recommendation {
    std::wstring encoderKey;
    VideoCodec codec = VideoCodec::HEVC;
    EncoderMode mode = EncoderMode::Hardware;
    uint32_t fps = 60, outputHeight = 0, bitrateKbps = 40000;
    bool tenBit = false, hdr = false;
    uint32_t audioChannels = 2;        // from the default output device: 2, 6 (5.1) or 8 (7.1)
    AudioCodec audioCodec = AudioCodec::AAC;
    std::vector<std::wstring> notes;   // why, in the current language
};

struct BenchResult {
    bool ok = false;
    CpuTopology cpu;
    DisplayInfo display;
    double mixMsamples = 0;            // audio mixing, million samples per second (one thread)
    std::vector<EncoderBenchResult> encoders;
    Recommendation rec;
    double seconds = 0;
};

// Runs on a worker thread (COM must be initialised on it). `caps` must have been probed.
// `outputDevice`: the default audio output (name + channels) the recommendation follows.
BenchResult RunBenchmark(const HwCaps& caps, const DisplayInfo& display, const AudioDeviceInfo& outputDevice, std::atomic<float>* progress);
void ApplyRecommendation(const Recommendation& r, Settings& s);

// The GUI runs the benchmark in a child process ("OpenREC.exe --bench-worker <result> <progress>
// <display>"): it opens every encoder driver in turn, and a driver fault must not take the app
// down. The worker writes its result as UTF-8 key=value lines.
bool SaveBenchResult(const BenchResult& r, const std::wstring& path);
bool LoadBenchResult(const std::wstring& path, BenchResult& r);
int RunBenchWorker(int argc, wchar_t** argv);
// Runs the worker (retrying once if it crashes) and waits for it. `progress` follows the worker.
BenchResult RunBenchmarkIsolated(uint32_t displayIndex, std::atomic<float>* progress);
