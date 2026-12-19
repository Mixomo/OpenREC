// State shared by the GUI files (main.cpp, ui.cpp, controls.cpp).
#pragma once

#include <windows.h>

#include "audio.h"
#include "capture.h"
#include "config.h"
#include "hw_caps.h"
#include "overlay.h"
#include "recorder.h"
#include "telemetry.h"
#include "video_encoder.h"

#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <vector>

#include "benchmark.h"
#include "cpu_tune.h"
#include "export.h"
#include "gif.h"
#include "input.h"

#include <memory>

enum class Page { Record, Video, Audio, Overlay, Input, Hotkeys, Tools, Settings, Hardware, Trim, Count };

struct MeterState {
    std::array<float, kMaxChannels> level{};   // smoothed (falls back slowly)
};

struct App {
    HINSTANCE inst = nullptr;
    HWND hwnd = nullptr;
    Settings s;
    HwCaps hw;
    Recorder rec;
    Telemetry tel;
    std::future<std::vector<EncoderProbeResult>> probe;

    std::vector<DisplayInfo> displays;
    std::vector<AudioDeviceInfo> renders, captures;
    std::vector<AudioAppInfo> apps;
    std::vector<CaptureWindowInfo> windows;

    std::string lastError;
    int listening = -1;       // hotkey capture: index into Settings::hotkeys, -1 idle
    Page page = Page::Record;
    bool micMuted = false;    // control bar "mute microphones"
    bool soundMuted = false;  // control bar "mute computer sound" (output and app sources)
    CursorMode lastVisibleCursor = CursorMode::Show;   // what "show pointer" brings back

    // Idle audio metering (Audio page open, not recording).
    AudioMixer monitor;
    std::wstring monitorSignature;
    std::vector<MeterState> sourceMeters;
    MeterState masterMeter;

    OverlayWindow overlayWin;
    InputOverlayWindow inputWin;
    bool overlayPageVisible = false;   // the Overlay page shows live values
    bool editPanels = false;           // on-screen panels can be dragged / resized
    bool inputHeld = false;            // this UI holds the input hooks (keys overlay on screen)

    // Screenshots
    std::future<std::pair<std::wstring, std::wstring>> shotJob;   // standalone shot: file, error
    bool shotPending = false;          // asked the recorder, waiting for its result
    std::string shotMessage;           // last result for the UI
    double shotMessageTime = 0;

    // Export / extract (Tools page)
    std::wstring exportInput;
    ExportWhat exportWhat = ExportWhat::AudioTracks;
    AudioFileFormat exportFormat = AudioFileFormat::WAV;
    uint32_t exportAc3Kbps = 0;   // 0 = by channel count
    std::future<ExportResult> exportJob;
    std::shared_ptr<std::atomic<float>> exportProgress = std::make_shared<std::atomic<float>>(0.0f);
    ExportResult exportLast;
    bool exportHasResult = false;
    // GIF: the chosen video (probed once per file) and the part of it to convert
    std::wstring exportProbePath;
    VideoProbe exportProbe;
    float exportGifStart = 0, exportGifLength = 0;   // seconds; length 0 = to the end

    // CPU policy and benchmark (Hardware page, first start)
    CpuTopology cpu;
    std::wstring cpuTuningText;        // what ApplyCpuTuning did
    std::future<BenchResult> benchJob;
    std::shared_ptr<std::atomic<float>> benchProgress = std::make_shared<std::atomic<float>>(0.0f);
    BenchResult benchLast;
    bool benchHasResult = false;
    bool benchApplied = false;
    bool firstRunOpen = false;         // the welcome / benchmark dialog is shown

    // Settings import / export and user presets (navigation column)
    std::string settingsIoMessage;
    bool settingsIoOk = true;

    // Countdown before a recording starts (Settings::countdown)
    bool countdownActive = false;
    std::chrono::steady_clock::time_point countdownEnd;

    std::array<bool, kHkCount> hotkeyFailed{};   // RegisterHotKey refused: another application owns the combination

    std::atomic<bool> restartPending{false};      // "Restart as administrator": UAC prompt up / closing
};

extern App g;

bool Probing();
void StartProbe();
void RefreshDevices();
void RefreshWindows();
void RefreshApps();
void StartOrStop();
void TogglePause();
void ToggleMicMute();
// Quick actions of the recording bar (config.h BarAction).
void RunBarAction(BarAction a);
bool BarActionOn(BarAction a);          // toggles: currently on (muted, shown, ...)
bool BarActionAvailable(BarAction a);   // false: greyed out (e.g. video-only while recording audio)
std::string BarActionState(BarAction a);   // short current state for tooltips, may be empty
void RegisterHotkeys();
void TakeScreenshotNow();
void ToggleOverlay();
void ToggleInputOverlay();
void RequestUiRebuild();                  // fonts / scale / skin / language changed
void ShowMainWindow();
void HideToTray();                         // hide the window; the first time also says where OpenRec went
bool StartWithWindows();                   // HKCU Run entry present
void SetStartWithWindows(bool on);         // starts hidden in the tray (--tray)
void OpenOutputFolder();
void ShowLastRecording();                  // Explorer with the last file selected
std::string HotkeyText(const Hotkey& h);
struct ID3D11Device;
struct ID3D11DeviceContext;
ID3D11Device* UiDevice();                   // the renderer's D3D11 device (main.cpp)
ID3D11DeviceContext* UiContext();           // its immediate context (main.cpp)
void PageTrim();                            // trim_page.cpp: the Trim page (open, cut the ends, save)
bool PickFolder(std::wstring& folder);
bool PickMediaFile(std::wstring& file);
void ExportSettingsFile();                 // save dialog -> a copy of the current settings
void ImportSettingsFile();                 // open dialog -> replaces and applies the settings
void StartExport();
// Countdown: seconds left (0 = none running); the start / stop shortcut or button cancels it.
double CountdownLeft();
void CancelCountdown();
// User presets: the whole configuration saved under a name (a .ini in the "presets" folder next to
// the settings file). Loading one applies it like an import.
std::vector<std::wstring> ListPresets();
bool SavePreset(const std::wstring& name);
bool LoadPreset(const std::wstring& name);
bool DeletePreset(const std::wstring& name);
bool RenamePreset(const std::wstring& from, const std::wstring& to);
// Applies the built-in "Default" preset (kDefaultPreset, config.h): the neutral recording setup OpenREC
// starts with, keeping the app's own preferences (language, look, output folder, tray, hotkeys).
bool LoadDefaultPreset();
void StartBenchmark();
bool BenchmarkRunning();
bool IsElevated();                         // OpenREC runs as administrator
// UAC prompt, then an elevated OpenREC opens on the same page and this one closes (not while recording).
void RestartAsAdmin();
void ApplyCpuPolicy();
uint32_t ActiveDisplayIndex();             // display that is (or would be) recorded
std::string EncoderLabel(const EncoderInfo& e, uint64_t displayLuid);
void DrawUi();                             // ui.cpp
