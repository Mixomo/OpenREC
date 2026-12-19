#include "config.h"

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>

// ---------------------------------------------------------------- language

namespace {
std::atomic<Lang> g_lang{Lang::Es};
}
Lang CurrentLang() { return g_lang.load(); }
void SetLang(Lang l) { g_lang = l; }
Lang SystemLang() {
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_SPANISH ? Lang::Es : Lang::En;
}

std::wstring ExeDir() {
    wchar_t path[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    std::wstring p(path, n);
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : p.substr(0, slash);
}

bool PortableMode() {
    // Portable release: an "OpenREC.portable" file next to the exe keeps the settings in that folder.
    static const bool portable = GetFileAttributesW((ExeDir() + L"\\OpenREC.portable").c_str()) != INVALID_FILE_ATTRIBUTES;
    return portable;
}

std::wstring SettingsFilePath() {
    if (PortableMode()) return ExeDir() + L"\\settings.ini";
    PWSTR appData = nullptr;
    std::wstring base = L".";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData))) {
        base = appData;
        CoTaskMemFree(appData);
    }
    std::wstring dir = base + L"\\OpenREC";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\settings.ini";
}

namespace {

std::wstring SettingsPath() { return SettingsFilePath(); }

std::wstring DefaultVideosDir() {
    PWSTR videos = nullptr;
    std::wstring result = L".";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &videos))) {
        result = videos;
        CoTaskMemFree(videos);
    }
    return result + L"\\OpenREC";
}

uint32_t ParseU32(const std::string& v, uint32_t fallback) {
    try { return static_cast<uint32_t>(std::stoul(v)); } catch (...) { return fallback; }
}

Hotkey ParseHotkey(const std::string& v) {
    // Format: "Ctrl+Shift+F6", "Alt+X", "vk123" for keys without a printable name; "" = unset
    Hotkey h{};
    std::stringstream ss(v);
    std::string tok;
    while (std::getline(ss, tok, '+')) {
        if (tok == "Ctrl") h.modifiers |= kModControl;
        else if (tok == "Alt") h.modifiers |= kModAlt;
        else if (tok == "Shift") h.modifiers |= kModShift;
        else if (tok == "Win") h.modifiers |= kModWin;
        else if (tok.rfind("vk", 0) == 0) h.vk = ParseU32(tok.substr(2), 0);
        else if (tok.size() >= 2 && (tok[0] == 'F' || tok[0] == 'f') && std::isdigit((unsigned char)tok[1]))
            h.vk = VK_F1 + ParseU32(tok.substr(1), 1) - 1;
        else if (tok.size() == 1) h.vk = (uint32_t)std::toupper((unsigned char)tok[0]);
    }
    return h;
}

std::string FormatHotkey(const Hotkey& h) {
    if (h.vk == 0) return "";
    std::string s;
    if (h.modifiers & kModControl) s += "Ctrl+";
    if (h.modifiers & kModAlt) s += "Alt+";
    if (h.modifiers & kModShift) s += "Shift+";
    if (h.modifiers & kModWin) s += "Win+";
    if (h.vk >= VK_F1 && h.vk <= VK_F24) s += "F" + std::to_string(h.vk - VK_F1 + 1);
    else if ((h.vk >= '0' && h.vk <= '9') || (h.vk >= 'A' && h.vk <= 'Z')) s += (char)h.vk;
    else s += "vk" + std::to_string(h.vk);
    return s;
}

const char* kHotkeyKeys[kHkCount] = {"toggleHotkey", "pauseHotkey", "screenshotHotkey", "micHotkey", "overlayHotkey",
                                     "inputOverlayHotkey", "soundHotkey", "showAppHotkey", "appSoundHotkey",
                                     "controlBarHotkey"};

std::string Hex6(uint32_t c) {
    char b[8];
    snprintf(b, sizeof(b), "%06X", c & 0xFFFFFF);
    return b;
}

} // namespace

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring FromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

const char* ToIni(VideoCodec c) {
    switch (c) {
        case VideoCodec::HEVC: return "hevc";
        case VideoCodec::AV1: return "av1";
        default: return "h264";
    }
}
const char* ToIni(EncoderMode m) {
    switch (m) {
        case EncoderMode::Hardware: return "hardware";
        case EncoderMode::Software: return "software";
        default: return "auto";
    }
}
const char* ToIni(RateControl r) {
    switch (r) {
        case RateControl::CBR: return "cbr";
        case RateControl::Quality: return "quality";
        default: return "vbr";
    }
}
double AspectRatio(AspectMode a, double native) {
    switch (a) {
        case AspectMode::Ratio16x9: return 16.0 / 9.0;
        case AspectMode::Ratio16x10: return 16.0 / 10.0;
        case AspectMode::Ratio21x9: return 21.0 / 9.0;
        case AspectMode::Ratio4x3: return 4.0 / 3.0;
        case AspectMode::Ratio1x1: return 1.0;
        case AspectMode::Ratio9x16: return 9.0 / 16.0;
        case AspectMode::Ratio32x9: return 32.0 / 9.0;
        case AspectMode::Ratio3x2: return 3.0 / 2.0;
        case AspectMode::Ratio4x5: return 4.0 / 5.0;
        default: return native;
    }
}

const char* ToIni(AspectMode a) {
    switch (a) {
        case AspectMode::Ratio16x9: return "16:9";
        case AspectMode::Ratio16x10: return "16:10";
        case AspectMode::Ratio21x9: return "21:9";
        case AspectMode::Ratio4x3: return "4:3";
        case AspectMode::Ratio1x1: return "1:1";
        case AspectMode::Ratio9x16: return "9:16";
        case AspectMode::Ratio32x9: return "32:9";
        case AspectMode::Ratio3x2: return "3:2";
        case AspectMode::Ratio4x5: return "4:5";
        default: return "native";
    }
}
const char* ToIni(AudioCodec a) {
    switch (a) {
        case AudioCodec::FLAC: return "flac";
        case AudioCodec::ALAC: return "alac";
        case AudioCodec::AC3: return "ac3";
        case AudioCodec::MP3: return "mp3";
        default: return "aac";
    }
}
const wchar_t* AudioCodecName(AudioCodec a) {
    switch (a) {
        case AudioCodec::FLAC: return L"FLAC (lossless)";
        case AudioCodec::ALAC: return L"ALAC (lossless)";
        case AudioCodec::AC3: return L"AC-3 (Dolby Digital)";
        case AudioCodec::MP3: return L"MP3";
        default: return L"AAC";
    }
}
const wchar_t* ContainerExt(Container c) {
    switch (c) {
        case Container::MPEGPS: return L".mpg";
        case Container::MKV: return L".mkv";
        case Container::MOV: return L".mov";
        case Container::AVI: return L".avi";
        case Container::WebM: return L".webm";
        default: return L".mp4";
    }
}
const wchar_t* AudioFileExt(AudioFileFormat f) {
    switch (f) {
        case AudioFileFormat::FLAC: return L".flac";
        case AudioFileFormat::WAV: return L".wav";
        case AudioFileFormat::MP3: return L".mp3";
        case AudioFileFormat::AC3: return L".ac3";
        default: return L".m4a";
    }
}
const char* HotkeyName(HotkeyId id) {
    switch (id) {
        case kHkToggle: return tr("Iniciar / detener", "Start / stop");
        case kHkPause: return tr("Pausar / reanudar", "Pause / resume");
        case kHkScreenshot: return tr("Captura de pantalla", "Screenshot");
        case kHkMic: return tr("Silenciar micrófonos", "Mute microphones");
        case kHkOverlay: return tr("Mostrar / ocultar overlay de métricas", "Show / hide metrics overlay");
        case kHkInputOverlay: return tr("Mostrar / ocultar teclas y ratón", "Show / hide keys and mouse");
        case kHkSound: return tr("Silenciar sonido del equipo", "Mute computer sound");
        case kHkShowApp: return tr("Mostrar OpenREC", "Show OpenREC");
        case kHkAppSound: return tr("Silenciar la app capturada", "Mute the captured app");
        case kHkControlBar: return tr("Mostrar / ocultar barra de grabación", "Show / hide recording bar");
        default: return "";
    }
}

namespace {
const char* const kBarActionIds[] = {"mic", "sound", "appsound", "shot", "cursor", "cursorstyle", "keysvideo", "keysscreen",
                                     "metricsvideo", "metricsscreen", "movepanels", "open"};
static_assert(std::size(kBarActionIds) == static_cast<size_t>(BarAction::Count));
}

const char* BarActionName(BarAction a) {
    switch (a) {
        case BarAction::Mic: return tr("Micrófonos", "Microphones");
        case BarAction::Sound: return tr("Sonido del equipo", "Computer sound");
        case BarAction::AppSound: return tr("Sonido de la app capturada", "Captured app's sound");
        case BarAction::Screenshot: return tr("Captura de pantalla", "Screenshot");
        case BarAction::Cursor: return tr("Mostrar / ocultar puntero", "Show / hide pointer");
        case BarAction::CursorStyle: return tr("Aspecto del puntero", "Pointer look");
        case BarAction::KeysVideo: return tr("Teclas y ratón en el vídeo", "Keys and mouse in the video");
        case BarAction::KeysScreen: return tr("Teclas y ratón en pantalla", "Keys and mouse on screen");
        case BarAction::MetricsVideo: return tr("Métricas en el vídeo", "Metrics in the video");
        case BarAction::MetricsScreen: return tr("Métricas en pantalla", "Metrics on screen");
        case BarAction::MovePanels: return tr("Mover paneles", "Move panels");
        case BarAction::OpenApp: return tr("Abrir OpenREC", "Open OpenREC");
        default: return "";
    }
}

const char* BarActionDesc(BarAction a) {
    switch (a) {
        case BarAction::Mic: return tr("Silencia o reactiva todas las entradas (micrófono, línea).", "Mutes or unmutes every input (microphone, line-in).");
        case BarAction::Sound: return tr("Silencia o reactiva las fuentes de salida y de aplicación.", "Mutes or unmutes the output and application sources.");
        case BarAction::AppSound: return tr("Silencia o reactiva solo el sonido de la app que grabas (sus fuentes de aplicación); el micrófono sigue.",
                                            "Mutes or unmutes only the sound of the app you record (its application sources); the microphone carries on.");
        case BarAction::Screenshot: return tr("Guarda el fotograma actual como imagen.", "Saves the current frame as an image.");
        case BarAction::Cursor: return tr("Quita el puntero del vídeo y lo devuelve con su aspecto anterior.", "Removes the pointer from the video and brings it back with its previous look.");
        case BarAction::CursorStyle: return tr("Alterna normal, resaltado, solo clics y oculto.", "Cycles normal, highlighted, clicks only and hidden.");
        case BarAction::KeysVideo: return tr("Muestra u oculta el panel de teclas en la grabación.", "Shows or hides the keys panel in the recording.");
        case BarAction::KeysScreen: return tr("Muestra u oculta el panel de teclas en tu pantalla (no se graba).", "Shows or hides the keys panel on your screen (not recorded).");
        case BarAction::MetricsVideo: return tr("Muestra u oculta el panel de FPS / CPU / GPU en la grabación.", "Shows or hides the FPS / CPU / GPU panel in the recording.");
        case BarAction::MetricsScreen: return tr("Muestra u oculta el panel de métricas en tu pantalla (no se graba).", "Shows or hides the metrics panel on your screen (not recorded).");
        case BarAction::MovePanels: return tr("Permite arrastrar los paneles en pantalla; los del vídeo los siguen.", "Lets you drag the on-screen panels; the video panels follow.");
        case BarAction::OpenApp: return tr("Muestra la ventana principal para cambiar más ajustes.", "Shows the main window to change more settings.");
        default: return "";
    }
}

wchar_t BarActionGlyph(BarAction a) {
    switch (a) {
        case BarAction::Mic: return 0xE720;
        case BarAction::Sound: return 0xE767;
        case BarAction::AppSound: return 0xE74C;
        case BarAction::Screenshot: return 0xE722;
        case BarAction::Cursor: return 0xE962;
        case BarAction::CursorStyle: return 0xE790;
        case BarAction::KeysVideo:
        case BarAction::KeysScreen: return 0xE765;
        case BarAction::MetricsVideo:
        case BarAction::MetricsScreen: return 0xE9D9;
        case BarAction::MovePanels: return 0xE7C2;
        case BarAction::OpenApp: return 0xE8A7;
        default: return L'?';
    }
}

bool BarActionVideoOnly(BarAction a) {
    return a == BarAction::Cursor || a == BarAction::CursorStyle || a == BarAction::KeysVideo || a == BarAction::MetricsVideo;
}

Settings Settings::Load() { return LoadFrom(SettingsPath(), nullptr); }
void Settings::Save() const { SaveTo(SettingsPath()); }

Settings Settings::LoadFrom(const std::wstring& path, bool* isOpenRec) {
    Settings s;
    s.outputDir = DefaultVideosDir();
    std::ifstream in(path);
    std::map<std::string, std::string> kv;
    std::string line;
    if (isOpenRec) *isOpenRec = false;
    while (std::getline(in, line)) {
        if (isOpenRec && (line.find("# OpenREC settings") != std::string::npos || line.find("# OpenRec settings") != std::string::npos)) *isOpenRec = true;
        if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);   // UTF-8 BOM (files saved by Notepad / PowerShell)
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        kv[line.substr(0, eq)] = line.substr(eq + 1);
    }
    auto get = [&](const char* k) -> std::string { auto it = kv.find(k); return it == kv.end() ? "" : it->second; };
    auto has = [&](const char* k) { return kv.count(k) != 0; };
    auto flag = [&](const char* k, bool def) { return has(k) ? get(k) == "1" : def; };
    auto u32 = [&](const char* k, uint32_t def, uint32_t lo, uint32_t hi) {
        return has(k) ? std::clamp(ParseU32(get(k), def), lo, hi) : def;
    };
    auto colour = [&](const char* k, uint32_t def) -> uint32_t {
        if (!has(k)) return def;
        try { return static_cast<uint32_t>(std::stoul(get(k), nullptr, 16)) & 0xFFFFFF; } catch (...) { return def; }
    };
    auto rate = [&](const char* k, double def, double lo, double hi) {
        if (!has(k)) return def;
        try { return std::clamp(std::stod(get(k)), lo, hi); } catch (...) { return def; }
    };
    auto fraction = [&](const char* k, float def) {
        if (!has(k)) return def;
        try { return std::clamp(std::stof(get(k)), 0.0f, 1.0f); } catch (...) { return def; }
    };
    auto placement = [&](const std::string& prefix, PanelPlacement def) {
        PanelPlacement p = def;
        p.corner = static_cast<OverlayCorner>(u32((prefix + "Corner").c_str(), static_cast<uint32_t>(def.corner), 0, 3));
        p.custom = flag((prefix + "Custom").c_str(), def.custom);
        p.x = fraction((prefix + "X").c_str(), def.x);
        p.y = fraction((prefix + "Y").c_str(), def.y);
        return p;
    };

    if (!get("outputDir").empty()) s.outputDir = FromUtf8(get("outputDir"));
    if (get("language") == "es" || get("language") == "en") s.language = get("language");
    s.uiScale = u32("uiScale", s.uiScale, 75, 200);
    s.uiFontSize = u32("uiFontSize", s.uiFontSize, 80, 150);
    if (get("skin") == "system") s.skin = Skin::System;
    s.firstRunDone = flag("firstRunDone", s.firstRunDone);
    s.pawnioAutoStart = flag("pawnioAutoStart", s.pawnioAutoStart);
    s.cpuTuning = flag("cpuTuning", s.cpuTuning);

    if (get("codec") == "h264") s.codec = VideoCodec::H264;
    else if (get("codec") == "av1") s.codec = VideoCodec::AV1;
    else if (get("codec") == "hevc") s.codec = VideoCodec::HEVC;
    if (get("encoder") == "hardware") s.encoderMode = EncoderMode::Hardware;
    else if (get("encoder") == "software") s.encoderMode = EncoderMode::Software;
    s.encoderKey = FromUtf8(get("encoderKey"));
    if (get("rateControl") == "cbr") s.rateControl = RateControl::CBR;
    else if (get("rateControl") == "quality") s.rateControl = RateControl::Quality;
    s.bitrateKbps = u32("bitrateKbps", s.bitrateKbps, 500, 500000);
    s.qualityLevel = u32("quality", s.qualityLevel, 1, 100);
    s.fps = rate("fps", s.fps, 1, kMaxFps);
    if (get("compare") == "grid") s.compare = CompareLayout::Grid;
    else if (get("compare") == "split") s.compare = CompareLayout::Split;
    else if (get("compare") == "files") s.compare = CompareLayout::Files;
    s.compareCount = u32("compareCount", s.compareCount, 2, kMaxCompare);
    for (uint32_t i = 0; i < kMaxCompare; ++i)
        s.compareFps[i] = rate(("compareFps" + std::to_string(i)).c_str(), s.compareFps[i], 1, kMaxFps);
    s.outputHeight = u32("outputHeight", 0, 0, 8192);
    s.captureMode = get("captureMode") == "window" ? CaptureMode::Window : CaptureMode::Display;
    s.windowExe = FromUtf8(get("windowExe"));
    s.windowTitle = FromUtf8(get("windowTitle"));
    s.cursor = static_cast<CursorMode>(u32("cursor", 0, 0, 3));
    if (get("clickEffect") == "touch") s.clickEffect = ClickEffect::Touch;
    else if (get("clickEffect") == "ripple") s.clickEffect = ClickEffect::Ripple;
    const std::string a = get("aspect");
    if (a == "16:9") s.aspect = AspectMode::Ratio16x9;
    else if (a == "16:10") s.aspect = AspectMode::Ratio16x10;
    else if (a == "21:9") s.aspect = AspectMode::Ratio21x9;
    else if (a == "4:3") s.aspect = AspectMode::Ratio4x3;
    else if (a == "1:1") s.aspect = AspectMode::Ratio1x1;
    else if (a == "9:16") s.aspect = AspectMode::Ratio9x16;
    else if (a == "32:9") s.aspect = AspectMode::Ratio32x9;
    else if (a == "3:2") s.aspect = AspectMode::Ratio3x2;
    else if (a == "4:5") s.aspect = AspectMode::Ratio4x5;
    s.tenBit = flag("tenBit", s.tenBit);
    s.vsyncCapture = flag("vsyncCapture", s.vsyncCapture);
    s.variableFps = flag("variableFps", s.variableFps);
    s.duplicationCapture = flag("duplicationCapture", s.duplicationCapture);
    s.gameCapture = flag("gameCapture", s.gameCapture);
    s.gameCaptureFrameGen = flag("gameCaptureFrameGen", s.gameCaptureFrameGen);
    s.hdr = flag("hdr", s.hdr);
    s.monitorIndex = ParseU32(get("monitor"), 0);

    s.recordKind = get("recordKind") == "audio"       ? RecordKind::AudioOnly
                   : get("recordKind") == "videoonly" ? RecordKind::VideoOnly
                                                      : RecordKind::Video;
    s.container = static_cast<Container>(u32("container", 0, 0, 6));
    s.faststart = flag("faststart", s.faststart);
    s.audioFile = static_cast<AudioFileFormat>(u32("audioFile", 0, 0, 5));
    s.audioTracks = static_cast<AudioTracks>(u32("audioTracks", 0, 0, 2));
    s.screenshotPng = flag("screenshotPng", s.screenshotPng);
    {
        GifOptions& gf = s.gif;
        gf.height = u32("gifHeight", gf.height, 0, 8192);
        gf.fps = rate("gifFps", gf.fps, 1, kGifMaxFps);
        gf.speed = u32("gifSpeed", gf.speed, 25, 400);
        gf.colors = u32("gifColors", gf.colors, 2, 256);
        gf.dither = static_cast<GifDither>(u32("gifDither", static_cast<uint32_t>(gf.dither), 0, 2));
        gf.palette = static_cast<GifPalette>(u32("gifPalette", static_cast<uint32_t>(gf.palette), 0, 1));
        gf.tolerance = u32("gifTolerance", gf.tolerance, 0, 48);
        gf.loops = u32("gifLoops", gf.loops, 0, 65535);
        gf.maxFrames = u32("gifMaxFrames", gf.maxFrames, 0, 100000);
    }

    if (has("audioSources")) {
        // audioSourceN = kind|gainDb|muted|deviceId   (kind: out, in, app)
        s.audioSources.clear();
        // No real limit on sources; the bound only guards against a corrupt or hand-edited file.
        const uint32_t n = std::min(ParseU32(get("audioSources"), 0), 4096u);
        for (uint32_t i = 0; i < n; ++i) {
            const std::string v = get(("audioSource" + std::to_string(i)).c_str());
            std::vector<std::string> f;
            std::stringstream ss(v);
            std::string tok;
            for (int k = 0; k < 3 && std::getline(ss, tok, '|'); ++k) f.push_back(tok);
            std::string rest;
            std::getline(ss, rest);
            if (f.size() < 3) continue;
            AudioSourceConfig c;
            c.kind = f[0] == "in" ? AudioSourceKind::Input : f[0] == "app" ? AudioSourceKind::App : AudioSourceKind::Output;
            try { c.gainDb = std::clamp(std::stof(f[1]), -60.0f, 12.0f); } catch (...) {}
            c.muted = f[2] == "1";
            c.deviceId = FromUtf8(rest);
            s.audioSources.push_back(c);
        }
    } else if (has("systemAudio") || has("micAudio")) {   // settings from older versions
        s.audioSources.clear();
        if (flag("systemAudio", true)) s.audioSources.push_back({AudioSourceKind::Output, FromUtf8(get("renderDevice"))});
        if (flag("micAudio", false)) s.audioSources.push_back({AudioSourceKind::Input, FromUtf8(get("captureDevice"))});
    }
    const uint32_t ch = ParseU32(get("audioChannels"), 2);
    s.audioChannels = (ch == 6 || ch == 8) ? ch : 2;
    if (get("audioCodec") == "flac") s.audioCodec = AudioCodec::FLAC;
    else if (get("audioCodec") == "alac") s.audioCodec = AudioCodec::ALAC;
    else if (get("audioCodec") == "ac3") s.audioCodec = AudioCodec::AC3;
    else if (get("audioCodec") == "mp3") s.audioCodec = AudioCodec::MP3;
    {
        const uint32_t k = ParseU32(get("ac3BitrateKbps"), 0);
        s.ac3BitrateKbps = (k == 192 || k == 256 || k == 384 || k == 448 || k == 640) ? k : 0;
    }
    const uint32_t ab = ParseU32(get("aacBitrateKbps"), 192);
    s.aacBitrateKbps = (ab == 96 || ab == 128 || ab == 160 || ab == 256 || ab == 320) ? ab : 192;

    // metrics overlay (older versions: overlayCorner / overlayScale / overlayCores)
    s.overlayVideo = flag("overlayVideo", s.overlayVideo);
    s.overlayScreen = flag("overlayScreen", s.overlayScreen);
    OverlayConfig& o = s.ov;
    o.layout = static_cast<OverlayLayout>(u32("ovLayout", 0, 0, 2));
    PanelPlacement defPlace;
    defPlace.corner = static_cast<OverlayCorner>(u32("overlayCorner", 0, 0, 3));
    o.place = placement("ovPlace", defPlace);
    o.scale = u32("ovScale", u32("overlayScale", o.scale, 50, 300), 50, 300);
    o.width = u32("ovWidth", o.width, 70, 250);
    if (!get("ovFont").empty()) o.font = FromUtf8(get("ovFont"));
    o.fontSize = u32("ovFontSize", o.fontSize, 60, 200);
    o.bg = colour("ovBg", o.bg);
    o.opacity = u32("ovOpacity", o.opacity, 0, 100);
    o.blur = u32("ovBlur", o.blur, 0, 60);
    o.radius = u32("ovRadius", o.radius, 0, 30);
    o.text = colour("ovText", o.text);
    o.label = colour("ovLabel", o.label);
    o.fpsColor = colour("ovFpsColor", o.fpsColor);
    o.cpuColor = colour("ovCpuColor", o.cpuColor);
    o.gpuColor = colour("ovGpuColor", o.gpuColor);
    o.ramColor = colour("ovRamColor", o.ramColor);
    o.graph = colour("ovGraph", o.graph);
    o.good = colour("ovGood", o.good);
    o.warn = colour("ovWarn", o.warn);
    o.bad = colour("ovBad", o.bad);
    o.fpsBad = u32("ovFpsBad", o.fpsBad, 1, 1000);
    o.fpsWarn = u32("ovFpsWarn", o.fpsWarn, 1, 1000);
    o.tempWarn = u32("ovTempWarn", o.tempWarn, 30, 120);
    o.tempHot = u32("ovTempHot", o.tempHot, 30, 120);
    o.loadWarn = u32("ovLoadWarn", o.loadWarn, 10, 100);
    o.stutter = u32("ovStutter", o.stutter, 110, 500);
    o.showStats = flag("ovShowStats", o.showStats);
    o.showGraph = flag("ovShowGraph", o.showGraph);
    o.showApp = flag("ovShowApp", o.showApp);
    o.showCpu = flag("ovShowCpu", o.showCpu);
    o.showGpu = flag("ovShowGpu", o.showGpu);
    o.showRam = flag("ovShowRam", o.showRam);
    o.showCores = flag("ovShowCores", flag("overlayCores", o.showCores));
    o.showNames = flag("ovShowNames", o.showNames);

    InputOverlayConfig& io = s.input;
    io.screen = flag("inScreen", io.screen);
    io.video = flag("inVideo", io.video);
    io.keys = flag("inKeys", io.keys);
    io.mouse = flag("inMouse", io.mouse);
    io.scroll = flag("inScroll", io.scroll);
    io.combosOnly = flag("inCombosOnly", io.combosOnly);
    io.place = placement("inPlace", io.place);
    io.scale = u32("inScale", io.scale, 50, 300);
    io.fadeMs = u32("inFadeMs", io.fadeMs, 300, 10000);

    s.countdown = u32("countdown", s.countdown, 0, 10);
    if (has("preset")) s.preset = FromUtf8(get("preset"));   // absent: no settings file yet (a fresh start is on Default)
    s.hideFromCapture = flag("hideFromCapture", s.hideFromCapture);
    s.controlBar = flag("controlBar", s.controlBar);
    s.controlsOverGames = flag("controlsOverGames", s.controlsOverGames);
    s.closeToTray = flag("closeToTray", s.closeToTray);
    s.minimizeToTray = flag("minimizeToTray", s.minimizeToTray);
    if (has("barActions")) {   // comma-separated ids; empty = no quick actions
        s.barActions.clear();
        std::stringstream ss(get("barActions"));
        std::string id;
        while (std::getline(ss, id, ',') && s.barActions.size() < kMaxBarActions)
            for (size_t i = 0; i < std::size(kBarActionIds); ++i)
                if (id == kBarActionIds[i] &&
                    std::find(s.barActions.begin(), s.barActions.end(), static_cast<BarAction>(i)) == s.barActions.end())
                    s.barActions.push_back(static_cast<BarAction>(i));
    }
    for (int i = 0; i < kHkCount; ++i)
        if (has(kHotkeyKeys[i])) s.hotkeys[i] = ParseHotkey(get(kHotkeyKeys[i]));
    return s;
}

bool Settings::SaveTo(const std::wstring& path) const {
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;
    out << "# OpenREC settings\n";
    out << "outputDir=" << ToUtf8(outputDir) << "\n";
    out << "language=" << language << "\n";
    out << "uiScale=" << uiScale << "\n";
    out << "uiFontSize=" << uiFontSize << "\n";
    out << "skin=" << (skin == Skin::System ? "system" : "openrec") << "\n";
    out << "firstRunDone=" << (firstRunDone ? 1 : 0) << "\n";
    out << "pawnioAutoStart=" << (pawnioAutoStart ? 1 : 0) << "\n";
    out << "cpuTuning=" << (cpuTuning ? 1 : 0) << "\n";
    out << "codec=" << ToIni(codec) << "\n";
    out << "encoder=" << ToIni(encoderMode) << "\n";
    out << "encoderKey=" << ToUtf8(encoderKey) << "\n";
    out << "rateControl=" << ToIni(rateControl) << "\n";
    out << "bitrateKbps=" << bitrateKbps << "\n";
    out << "quality=" << qualityLevel << "\n";
    out << "fps=" << RateText(fps) << "\n";
    out << "compare=" << (compare == CompareLayout::Grid ? "grid" : compare == CompareLayout::Split ? "split" : compare == CompareLayout::Files ? "files" : "off") << "\n";
    out << "compareCount=" << compareCount << "\n";
    for (uint32_t i = 0; i < kMaxCompare; ++i) out << "compareFps" << i << "=" << RateText(compareFps[i]) << "\n";
    out << "outputHeight=" << outputHeight << "\n";
    out << "aspect=" << ToIni(aspect) << "\n";
    out << "tenBit=" << (tenBit ? 1 : 0) << "\n";
    out << "vsyncCapture=" << (vsyncCapture ? 1 : 0) << "\n";
    out << "variableFps=" << (variableFps ? 1 : 0) << "\n";
    out << "duplicationCapture=" << (duplicationCapture ? 1 : 0) << "\n";
    out << "gameCapture=" << (gameCapture ? 1 : 0) << "\n";
    out << "gameCaptureFrameGen=" << (gameCaptureFrameGen ? 1 : 0) << "\n";
    out << "hdr=" << (hdr ? 1 : 0) << "\n";
    out << "monitor=" << monitorIndex << "\n";
    out << "captureMode=" << (captureMode == CaptureMode::Window ? "window" : "display") << "\n";
    out << "windowExe=" << ToUtf8(windowExe) << "\n";
    out << "windowTitle=" << ToUtf8(windowTitle) << "\n";
    out << "cursor=" << static_cast<int>(cursor) << "\n";
    out << "clickEffect=" << (clickEffect == ClickEffect::Touch ? "touch" : clickEffect == ClickEffect::Ripple ? "ripple" : "rings") << "\n";
    out << "recordKind=" << (recordKind == RecordKind::AudioOnly ? "audio" : recordKind == RecordKind::VideoOnly ? "videoonly" : "video") << "\n";
    out << "container=" << static_cast<int>(container) << "\n";
    out << "faststart=" << (faststart ? 1 : 0) << "\n";
    out << "audioFile=" << static_cast<int>(audioFile) << "\n";
    out << "audioTracks=" << static_cast<int>(audioTracks) << "\n";
    out << "screenshotPng=" << (screenshotPng ? 1 : 0) << "\n";
    out << "gifHeight=" << gif.height << "\ngifFps=" << RateText(gif.fps) <<"\ngifSpeed=" << gif.speed << "\ngifColors=" << gif.colors
        << "\ngifDither=" << static_cast<int>(gif.dither) << "\ngifPalette=" << static_cast<int>(gif.palette)
        << "\ngifTolerance=" << gif.tolerance << "\ngifLoops=" << gif.loops << "\ngifMaxFrames=" << gif.maxFrames << "\n";
    out << "audioSources=" << audioSources.size() << "\n";
    for (size_t i = 0; i < audioSources.size(); ++i) {
        const auto& c = audioSources[i];
        out << "audioSource" << i << "="
            << (c.kind == AudioSourceKind::Input ? "in" : c.kind == AudioSourceKind::App ? "app" : "out") << "|"
            << c.gainDb << "|" << (c.muted ? 1 : 0) << "|" << ToUtf8(c.deviceId) << "\n";
    }
    out << "audioChannels=" << audioChannels << "\n";
    out << "audioCodec=" << ToIni(audioCodec) << "\n";
    out << "aacBitrateKbps=" << aacBitrateKbps << "\n";
    out << "ac3BitrateKbps=" << ac3BitrateKbps << "\n";

    out << "overlayVideo=" << (overlayVideo ? 1 : 0) << "\n";
    out << "overlayScreen=" << (overlayScreen ? 1 : 0) << "\n";
    auto place = [&](const char* prefix, const PanelPlacement& p) {
        out << prefix << "Corner=" << static_cast<int>(p.corner) << "\n";
        out << prefix << "Custom=" << (p.custom ? 1 : 0) << "\n";
        out << prefix << "X=" << p.x << "\n";
        out << prefix << "Y=" << p.y << "\n";
    };
    const OverlayConfig& o = ov;
    out << "ovLayout=" << static_cast<int>(o.layout) << "\n";
    place("ovPlace", o.place);
    out << "ovScale=" << o.scale << "\n";
    out << "ovWidth=" << o.width << "\n";
    out << "ovFont=" << ToUtf8(o.font) << "\n";
    out << "ovFontSize=" << o.fontSize << "\n";
    out << "ovBg=" << Hex6(o.bg) << "\n";
    out << "ovOpacity=" << o.opacity << "\n";
    out << "ovBlur=" << o.blur << "\n";
    out << "ovRadius=" << o.radius << "\n";
    out << "ovText=" << Hex6(o.text) << "\n";
    out << "ovLabel=" << Hex6(o.label) << "\n";
    out << "ovFpsColor=" << Hex6(o.fpsColor) << "\n";
    out << "ovCpuColor=" << Hex6(o.cpuColor) << "\n";
    out << "ovGpuColor=" << Hex6(o.gpuColor) << "\n";
    out << "ovRamColor=" << Hex6(o.ramColor) << "\n";
    out << "ovGraph=" << Hex6(o.graph) << "\n";
    out << "ovGood=" << Hex6(o.good) << "\n";
    out << "ovWarn=" << Hex6(o.warn) << "\n";
    out << "ovBad=" << Hex6(o.bad) << "\n";
    out << "ovFpsBad=" << o.fpsBad << "\n";
    out << "ovFpsWarn=" << o.fpsWarn << "\n";
    out << "ovTempWarn=" << o.tempWarn << "\n";
    out << "ovTempHot=" << o.tempHot << "\n";
    out << "ovLoadWarn=" << o.loadWarn << "\n";
    out << "ovStutter=" << o.stutter << "\n";
    out << "ovShowStats=" << (o.showStats ? 1 : 0) << "\n";
    out << "ovShowGraph=" << (o.showGraph ? 1 : 0) << "\n";
    out << "ovShowApp=" << (o.showApp ? 1 : 0) << "\n";
    out << "ovShowCpu=" << (o.showCpu ? 1 : 0) << "\n";
    out << "ovShowGpu=" << (o.showGpu ? 1 : 0) << "\n";
    out << "ovShowRam=" << (o.showRam ? 1 : 0) << "\n";
    out << "ovShowCores=" << (o.showCores ? 1 : 0) << "\n";
    out << "ovShowNames=" << (o.showNames ? 1 : 0) << "\n";

    const InputOverlayConfig& io = input;
    out << "inScreen=" << (io.screen ? 1 : 0) << "\n";
    out << "inVideo=" << (io.video ? 1 : 0) << "\n";
    out << "inKeys=" << (io.keys ? 1 : 0) << "\n";
    out << "inMouse=" << (io.mouse ? 1 : 0) << "\n";
    out << "inScroll=" << (io.scroll ? 1 : 0) << "\n";
    out << "inCombosOnly=" << (io.combosOnly ? 1 : 0) << "\n";
    place("inPlace", io.place);
    out << "inScale=" << io.scale << "\n";
    out << "inFadeMs=" << io.fadeMs << "\n";

    out << "countdown=" << countdown << "\n";
    out << "preset=" << ToUtf8(preset) << "\n";
    out << "hideFromCapture=" << (hideFromCapture ? 1 : 0) << "\n";
    out << "controlBar=" << (controlBar ? 1 : 0) << "\n";
    out << "controlsOverGames=" << (controlsOverGames ? 1 : 0) << "\n";
    out << "closeToTray=" << (closeToTray ? 1 : 0) << "\n";
    out << "minimizeToTray=" << (minimizeToTray ? 1 : 0) << "\n";
    out << "barActions=";
    for (size_t i = 0; i < barActions.size(); ++i) out << (i ? "," : "") << kBarActionIds[static_cast<size_t>(barActions[i])];
    out << "\n";
    for (int i = 0; i < kHkCount; ++i) out << kHotkeyKeys[i] << "=" << FormatHotkey(hotkeys[i]) << "\n";
    out.close();
    return !out.fail();
}

std::wstring Settings::ResolvedOutputDir() const {
    std::wstring dir = outputDir.empty() ? DefaultVideosDir() : outputDir;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return dir;
}

Lang Settings::ResolvedLang() const {
    if (language == "es") return Lang::Es;
    if (language == "en") return Lang::En;
    return SystemLang();
}
