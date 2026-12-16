// WASAPI audio: endpoint / application enumeration, shared-mode capture and the mixer.
// Every source is delivered as 48 kHz float with the recording's channel layout (2.0, 5.1 or 7.1):
// device sources let WASAPI up/down-mix (AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM); application sources
// (process loopback, always stereo) are placed on the front left/right channels.
#pragma once

#include "config.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AudioDeviceInfo {
    std::wstring id;
    std::wstring name;
    uint32_t channels = 0;   // native channel count of the endpoint's mix format
    bool isDefault = false;
};

struct AudioAppInfo {
    uint32_t pid = 0;
    std::wstring exe;        // e.g. "spotify.exe"
    std::wstring title;      // display name of the session or main window
};

std::vector<AudioDeviceInfo> ListAudioEndpoints(bool capture);
// Processes that currently have an audio session on any output device.
std::vector<AudioAppInfo> ListAudioApps();
// Channel mask for an interleaved layout (KSAUDIO_SPEAKER_*): 2 = stereo, 6 = 5.1, 8 = 7.1.
uint32_t ChannelMask(uint32_t channels);
const char* ChannelName(uint32_t channels, uint32_t index);   // "L", "R", "C", "LFE", ...

constexpr size_t kMaxChannels = 8;

class AudioSource {
public:
    static constexpr uint32_t kRate = 48000;
    // Jitter buffer: Read() keeps this much audio queued so a packet arriving a little late never
    // leaves a hole (a click). Callers pull audio this much later than real time to stay in sync.
    static constexpr uint32_t kLatencyFrames = kRate * 40 / 1000;

    // targetPid: process whose audio an App source with an empty exe captures (the captured window's app).
    bool Start(const AudioSourceConfig& cfg, uint32_t channels, uint32_t targetPid, std::wstring& error);
    void Stop();
    void Clear();                                 // drop queued audio (used on resume)
    // Appends exactly `frames` frames to out, gain applied. The device clock and the caller's clock
    // drift apart slowly; that is absorbed by resampling by a fraction of a percent instead of
    // dropping or padding samples. Silence only where the source really had nothing (e.g. an
    // output that plays nothing delivers no loopback packets).
    void Read(std::vector<float>& out, size_t frames);
    bool running() const { return running_; }

    void SetGain(float db, bool muted);
    // Highest absolute sample per channel since the previous call (after gain).
    std::array<float, kMaxChannels> TakePeaks();
    std::wstring label;                           // shown in the mixer

private:
    void Run();

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::mutex mutex_;
    std::deque<float> queue_;     // interleaved, `channels_` per frame
    double pos_ = 0;              // fractional read position in queue_ (frames)
    double fillError_ = 0;        // smoothed (queued - kLatencyFrames), seconds
    bool resync_ = true;          // start / after a gap: line the queue up again before reading
    std::array<float, kMaxChannels> prev_{};   // last frame consumed (interpolation history)
    uint32_t channels_ = 2;       // output layout
    uint32_t inChannels_ = 2;     // what the stream delivers (2 for app sources)
    std::atomic<float> gain_{1.0f};
    std::array<std::atomic<float>, kMaxChannels> peaks_{};
    void* client_ = nullptr;      // IAudioClient*
    void* capture_ = nullptr;     // IAudioCaptureClient*
};

// Sums the configured sources. Used by the recorder, and by the GUI to drive the meters while idle.
class AudioMixer {
public:
    ~AudioMixer() { Stop(); }
    // Starts every source; failures are reported in `errors` and that source stays silent.
    void Start(const std::vector<AudioSourceConfig>& sources, uint32_t channels, uint32_t targetPid,
               std::vector<std::wstring>& errors);
    void Stop();
    bool Active() const { return !sources_.empty(); }
    size_t SourceCount() const { return sources_.size(); }
    uint32_t Channels() const { return channels_; }

    // Sums `frames` frames of every source into `out`; with `perSource`, also returns each source's
    // own audio (same layout, gain applied) for separate tracks.
    void Mix(std::vector<float>& out, size_t frames, std::vector<std::vector<float>>* perSource = nullptr);
    std::wstring SourceLabel(size_t index) const { return index < sources_.size() ? sources_[index]->label : L""; }
    void Clear();
    void SetGain(size_t index, float db, bool muted);
    std::array<float, kMaxChannels> TakeSourcePeaks(size_t index);
    std::array<float, kMaxChannels> TakeMasterPeaks();

    // Idle metering: pulls and discards audio on a thread so the meters move without recording.
    void StartMonitor();

private:
    std::vector<std::unique_ptr<AudioSource>> sources_;
    std::vector<float> scratch_;
    uint32_t channels_ = 2;
    std::array<std::atomic<float>, kMaxChannels> master_{};
    std::thread monitor_;
    std::atomic<bool> monitorStop_{false};
};

float DbToGain(float db);
