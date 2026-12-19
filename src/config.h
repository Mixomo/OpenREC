// Persistent settings (%APPDATA%\OpenRec\settings.ini, plain key=value).
#pragma once

#include "hw_caps.h"
#include "i18n.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

enum class RateControl { CBR, VBR, Quality };
enum class EncoderMode { Auto, Hardware, Software };
enum class AspectMode { Native, Ratio16x9, Ratio16x10, Ratio21x9, Ratio4x3, Ratio1x1, Ratio9x16, Ratio32x9, Ratio3x2, Ratio4x5 };
// Width / height of the output for an aspect mode (`native`: the source's own ratio).
double AspectRatio(AspectMode a, double native);
// AC3: Dolby Digital, encoded by OpenRec (Ac3Encoder) and muxed as a compressed stream; up to 5.1.
// MP3 is encoded by ffmpeg (libmp3lame) after the recording: the recording's own audio is AAC.
enum class AudioCodec { AAC, FLAC, ALAC, AC3, MP3 };
enum class OverlayCorner { TopLeft, TopRight, BottomLeft, BottomRight };
enum class CaptureMode { Display, Window };

// What gets recorded. VideoOnly: a video file without any audio track (the mixer is not opened).
enum class RecordKind { Video, AudioOnly, VideoOnly };
inline bool HasVideo(RecordKind k) { return k != RecordKind::AudioOnly; }
inline bool HasAudio(RecordKind k) { return k != RecordKind::VideoOnly; }
// Video file container (all written by Media Foundation's sink writer). MPEGPS uses Media Foundation's
// "MPEG-2" sink, which writes an MPEG-2 Program Stream (pack headers 00 00 01 BA, not a transport
// stream), saved as .mpg. Older OpenRec versions named those files .ts; the settings index is unchanged.
// MKV, MOV, AVI and WebM are written by ffmpeg (ffmpeg.exe next to OpenREC.exe): the recording goes to an
// MP4 first and is converted when it stops (remux.h).
enum class Container { MP4, FragmentedMP4, MPEGPS, MKV, MOV, AVI, WebM };
// Audio-only file formats.
// AC3: Dolby Digital as a raw .ac3 elementary stream, one file per track, up to 5.1.
enum class AudioFileFormat { M4A_AAC, M4A_ALAC, FLAC, WAV, MP3, AC3 };
// Audio tracks of a video file.
enum class AudioTracks {
    Mix,             // one track: the mix
    MixAndSources,   // track 1: the mix, then one track per mixer source
    Sources,         // one track per mixer source, no mix
};
// Mouse pointer in the recording.
enum class CursorMode {
    Show,         // the pointer as Windows draws it
    Hide,         // no pointer
    Highlight,    // pointer with a soft halo, plus a ring on every click
    ClicksOnly,   // no pointer, only the click rings
};
// How clicks are drawn in the Highlight and ClicksOnly pointer modes.
enum class ClickEffect {
    Rings,    // a coloured ring per click (left red, right blue, middle green)
    Touch,    // Android "show taps": a translucent disc under the pointer while a button is held
    Ripple,   // water drop: concentric waves spreading from the click
};
// GUI skin.
enum class Skin { OpenRec, System };   // OpenRec: graphite + red; System: Windows accent colour
// Layout of the metrics overlay.
enum class OverlayLayout { Full, Compact, Minimal };

// One input of the audio mixer.
enum class AudioSourceKind {
    Output,   // loopback of a render device (what it plays)
    Input,    // microphone / line-in
    App,      // one application's audio (process loopback); empty exe = the captured window's app
};

struct AudioSourceConfig {
    AudioSourceKind kind = AudioSourceKind::Output;
    std::wstring deviceId;   // Output/Input: endpoint id, empty = default device. App: exe name.
    float gainDb = 0.0f;     // -60 .. +12
    bool muted = false;
};

// Same values as the Win32 MOD_* constants (kept here so this header needs no windows.h).
constexpr uint32_t kModAlt = 0x0001, kModControl = 0x0002, kModShift = 0x0004, kModWin = 0x0008;

struct Hotkey {
    uint32_t modifiers = 0;   // kModControl | kModAlt | kModShift | kModWin
    uint32_t vk = 0;          // virtual-key code; 0 = unset
};

// Configurable quick actions of the floating recording bar (next to the fixed pause and stop
// buttons). Everything here can change while recording.
enum class BarAction {
    Mic,             // mute / unmute the microphones (input sources)
    Sound,           // mute / unmute the computer sound (output and app sources)
    AppSound,        // mute / unmute the captured app's own sound (its application sources)
    Screenshot,
    Cursor,          // pointer shown / hidden in the video
    CursorStyle,     // cycle the pointer look: normal, highlighted, clicks only, hidden
    KeysVideo,       // keys / mouse panel burned into the video
    KeysScreen,      // keys / mouse panel on screen
    MetricsVideo,    // metrics panel burned into the video
    MetricsScreen,   // metrics panel on screen
    MovePanels,      // on-screen panels can be dragged (the video panels follow)
    OpenApp,         // show the main window
    Count
};
constexpr size_t kMaxBarActions = 8;

enum HotkeyId { kHkToggle, kHkPause, kHkScreenshot, kHkMic, kHkOverlay, kHkInputOverlay, kHkSound, kHkShowApp, kHkAppSound, kHkControlBar, kHkCount };

constexpr double kMaxFps = 500;          // frame rates are real numbers: 29.97, 59.94, 143.91...
constexpr uint32_t kMaxCompare = 4;

// Frame rate as text, for the settings file and the labels: "60", "29.97", "143.91" (no trailing zeros).
inline std::string RateText(double fps) {
    char b[32];
    snprintf(b, sizeof(b), "%.3f", fps);
    std::string s = b;
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return s;
}

// The same rate as a Media Foundation ratio, to three decimals: 59.94 -> 59940/1000, 60 -> 60/1.
inline void RateRatio(double fps, uint32_t& num, uint32_t& den) {
    num = static_cast<uint32_t>(std::max(1.0, std::round(fps * 1000.0)));
    den = 1000;
    uint32_t a = num, b = den;
    while (b) { const uint32_t t = a % b; a = b; b = t; }
    num /= a;
    den /= a;
}
enum class CompareLayout {
    Off,
    Grid,    // each output is the whole image at full size, in a cell of a bigger video (2 side by side, 3-4 in two rows)
    Split,   // each output is a vertical strip of the same full-size image (2 = left / right halves)
    Files,   // each output is a full video file of its own
};

// Where a floating panel sits: a corner of the screen / video, or a free position (fractions of
// the area, top-left of the panel) after the user dragged it.
struct PanelPlacement {
    OverlayCorner corner = OverlayCorner::TopLeft;
    bool custom = false;
    float x = 0.02f, y = 0.02f;
};

// Colours are 0xRRGGBB.
struct OverlayConfig {
    OverlayLayout layout = OverlayLayout::Full;
    PanelPlacement place;
    uint32_t scale = 100;        // percent, on top of the automatic size for the resolution
    uint32_t width = 100;        // panel width, percent of the default
    std::wstring font = L"Segoe UI Variable Text";
    uint32_t fontSize = 100;     // percent
    uint32_t bg = 0x26272B;      // mica-like graphite
    uint32_t opacity = 74;       // background opacity, percent
    uint32_t blur = 14;          // background blur radius (px at 1080p); 0 = off
    uint32_t radius = 12;        // corner radius
    uint32_t text = 0xF3F3F5, label = 0x9DA1AB;
    uint32_t fpsColor = 0x60CDFF, cpuColor = 0x4CC2FF, gpuColor = 0x6CCB5F, ramColor = 0xF7B955, graph = 0x60CDFF;
    uint32_t good = 0x6CCB5F, warn = 0xFCE100, bad = 0xFF6B6B;
    uint32_t fpsBad = 30, fpsWarn = 60;      // FPS below these: red / yellow (above: green)
    uint32_t tempWarn = 75, tempHot = 90;    // °C
    uint32_t loadWarn = 95;                  // usage % shown in the warning colour
    uint32_t stutter = 180;                  // frame time above this % of the average = stutter (red in the graph)
    bool showStats = true, showGraph = true, showApp = true, showCpu = true, showGpu = true, showRam = true,
         showCores = true, showNames = true;
};

// Keys / mouse overlay ("key viewer").
struct InputOverlayConfig {
    bool screen = false, video = false;
    bool keys = true, mouse = true, scroll = true;
    bool combosOnly = false;     // only shortcuts (keys with Ctrl/Alt/Win), never plain typing
    PanelPlacement place{OverlayCorner::BottomLeft};
    uint32_t scale = 100;
    uint32_t fadeMs = 1600;      // how long a key stays visible after release
};

// Animated GIF export (Tools > Export).
enum class GifDither {
    None,             // nearest palette colour: flat areas, smallest files
    FloydSteinberg,   // error diffusion: smoothest gradients
    Ordered,          // 8x8 Bayer pattern: stable between frames, compresses better than error diffusion
};
enum class GifPalette {
    Global,     // one palette for the whole GIF, built from every frame (needs two passes over the video)
    PerFrame,   // a palette for each frame: better colour when scenes change, slightly bigger
};
struct GifOptions {
    uint32_t height = 480;       // output height, width follows the video's aspect; 0 = original size
    double fps = 15;             // 1..50 (GIF delays are in 1/100 s; browsers slow down anything faster than 50)
    uint32_t speed = 100;        // playback speed, percent (25..400)
    uint32_t colors = 256;       // 2..256
    GifDither dither = GifDither::FloydSteinberg;
    GifPalette palette = GifPalette::Global;
    uint32_t tolerance = 4;      // 0..48: a pixel that changed less than this (0-255 per channel) is not redrawn
    uint32_t loops = 0;          // 0 = forever, otherwise how many times it plays
    uint32_t maxFrames = 0;      // 0 = no limit
};
// GIF frame times are in 1/100 s: 100 fps (1/100 s each) is the format's limit. Most decoders (browsers,
// Discord...) show 1/100 s frames as 1/10 s, so above kGifSafeFps a GIF only plays right in some viewers.
constexpr double kGifMaxFps = 100;
constexpr double kGifSafeFps = 50;

// The built-in "Default" preset: not a file (user preset names can never contain '*'); a fresh
// configuration starts on it.
inline constexpr wchar_t kDefaultPreset[] = L"*default";

struct Settings {
    std::wstring outputDir;                  // empty = Videos\OpenREC

    // App
    std::string language = "auto";           // auto, es, en
    uint32_t uiScale = 100;                  // percent on top of the monitor DPI
    uint32_t uiFontSize = 100;               // percent
    Skin skin = Skin::OpenRec;
    bool firstRunDone = false;               // the first-run benchmark has been offered
    bool pawnioAutoStart = false;            // start the PawnIO sensor helper with OpenRec (UAC prompt)
    bool cpuTuning = true;                   // no EcoQoS; multi-CCD Ryzen: OpenRec on the CCD games use least (cpu_tune.h)

    // Source
    CaptureMode captureMode = CaptureMode::Display;
    uint32_t monitorIndex = 0;
    std::wstring windowExe, windowTitle;     // window capture target (re-found by exe, then title)
    CursorMode cursor = CursorMode::Show;
    ClickEffect clickEffect = ClickEffect::Rings;

    // Output
    RecordKind recordKind = RecordKind::Video;
    Container container = Container::MP4;
    bool faststart = true;                   // MP4: index (moov) written first, so the file plays while it downloads or uploads
    AudioFileFormat audioFile = AudioFileFormat::M4A_AAC;
    AudioTracks audioTracks = AudioTracks::Mix;
    bool screenshotPng = true;               // false = JPEG
    GifOptions gif;                          // GIF export

    // Video
    VideoCodec codec = VideoCodec::H264;     // plays everywhere; the first-run benchmark may recommend another
    EncoderMode encoderMode = EncoderMode::Auto;
    std::wstring encoderKey;                 // EncoderInfo::Key(); empty = choose automatically
    RateControl rateControl = RateControl::VBR;
    uint32_t bitrateKbps = 16000;            // 1080p60 H.264: 16 Mbit/s keeps gameplay clean with margin (40 was far above what sharing needs)
    uint32_t qualityLevel = 75;              // 1-100, used by Quality rate control
    double fps = 60;                         // any value 1..kMaxFps, decimals allowed (29.97, 59.94...)
    // Frame rate comparison: the same image recorded as 2-4 outputs, each taking a new frame at its own
    // rate: a full-size grid in one video (at the highest rate), strips of one image, or one file each.
    CompareLayout compare = CompareLayout::Off;
    uint32_t compareCount = 2;               // 2..kMaxCompare
    double compareFps[kMaxCompare] = {60, 30, 120, 24};
    // Frame rate of the video file: `fps`, or in a comparison the highest output rate.
    double RecordingFps() const {
        if (compare == CompareLayout::Off) return fps;
        double m = 1;
        const uint32_t n = compare == CompareLayout::Split ? 2 : compareCount;   // split: A / B halves
        for (uint32_t i = 0; i < n && i < kMaxCompare; ++i) m = compareFps[i] > m ? compareFps[i] : m;
        return m;
    }
    uint32_t outputHeight = 1080;            // 0 = native; otherwise any height, lower or higher (GPU-scaled)
    AspectMode aspect = AspectMode::Native;
    bool vsyncCapture = true;                // take frames in step with the display's refresh (no judder)
    bool variableFps = false;                // variable frame rate file: one frame per new image at its real time, `fps` = maximum
    bool duplicationCapture = false;         // display capture through Desktop Duplication instead of WGC
    bool gameCapture = false;                // window capture through the Present hook (game_capture.h), WGC as fallback
    bool gameCaptureFrameGen = false;        // also hook games running frame generation with its own swap chain (risky)
    bool tenBit = false;                     // 10-bit encode (HEVC Main10 / AV1 10-bit)
    bool hdr = false;                        // HDR10 (PQ, BT.2020) when the display is in HDR mode

    // Audio
    std::vector<AudioSourceConfig> audioSources{AudioSourceConfig{}};   // default: the default output device
    uint32_t audioChannels = 2;              // 2, 6 (5.1) or 8 (7.1)
    AudioCodec audioCodec = AudioCodec::AAC;
    uint32_t aacBitrateKbps = 192;           // 96, 128, 160, 192, 256, 320 (160 is stereo only: 5.1 uses 192)
    uint32_t ac3BitrateKbps = 0;             // 0 = by channel count (192 stereo, 448 for 5.1); else 192..640

    // Metrics overlay
    bool overlayVideo = false;               // burn the metrics panel into the recording
    bool overlayScreen = false;              // show it on screen (excluded from the capture)
    OverlayConfig ov;
    InputOverlayConfig input;

    // Behaviour
    uint32_t countdown = 0;                  // seconds shown before a recording starts (0 = none, up to 10)
    bool hideFromCapture = false;            // OpenREC's main window never appears in a capture (WDA_EXCLUDEFROMCAPTURE)
    bool controlBar = true;                  // floating recording controls (never captured)
    bool controlsOverGames = true;           // floating bar and "saved" notice also over a full-screen app or game (costs a game VRR while shown)
    std::vector<BarAction> barActions{BarAction::Mic, BarAction::Screenshot, BarAction::Cursor, BarAction::KeysVideo};
    bool closeToTray = true;                 // the window's X hides OpenRec in the tray (false: exits)
    bool minimizeToTray = false;             // minimising hides it in the tray instead of the taskbar

    std::wstring preset = kDefaultPreset;    // name of the preset last loaded or saved (empty = none)

    // Hotkeys
    Hotkey hotkeys[kHkCount] = {
        {kModControl | kModShift, 0x75 /* F6 */},  {kModControl | kModShift, 0x76 /* F7 */},
        {kModControl | kModShift, 0x77 /* F8 */},  {kModControl | kModShift, 0x78 /* F9 */},
        {kModControl | kModShift, 0x79 /* F10 */}, {kModControl | kModShift, 0x7A /* F11 */},
        {}, {}, {},   // mute computer sound, show OpenREC, mute the captured app: unassigned
        {kModControl | kModShift, 0x74 /* F5 */},   // show / hide the floating bar
    };

    static Settings Load();
    void Save() const;
    // Any settings file (import / export). `isOpenRec` is set when the file carries OpenRec's header.
    static Settings LoadFrom(const std::wstring& path, bool* isOpenRec);
    bool SaveTo(const std::wstring& path) const;
    std::wstring ResolvedOutputDir() const;
    Lang ResolvedLang() const;
};

std::string ToUtf8(const std::wstring& w);
std::wstring FromUtf8(const std::string& s);
// Folder of OpenRec.exe, and the settings file in use (next to the exe in a portable release).
std::wstring ExeDir();
std::wstring SettingsFilePath();
bool PortableMode();
const char* ToIni(VideoCodec c);
const char* ToIni(EncoderMode m);
const char* ToIni(RateControl r);
const char* ToIni(AspectMode a);
const char* ToIni(AudioCodec a);
const wchar_t* AudioCodecName(AudioCodec a);
const wchar_t* ContainerExt(Container c);
const wchar_t* AudioFileExt(AudioFileFormat f);
const char* HotkeyName(HotkeyId id);   // localized action name
const char* BarActionName(BarAction a);   // localized
const char* BarActionDesc(BarAction a);   // localized one-line description
wchar_t BarActionGlyph(BarAction a);      // Segoe Fluent Icons code point
bool BarActionVideoOnly(BarAction a);     // meaningless in an audio-only recording
