// Main window contents: navigation on the left, one page of settings cards on the right.
// Every string is written in Spanish and English next to each other: tr("es", "en").
#include "capture.h"
#include "app.h"
#include "cursor.h"
#include "fluent.h"
#include "pawnio.h"
#include "remux.h"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "imgui.h"

using namespace fl;

float g_layoutScrollY = -1;     // layout check (layout_check.cpp): page scroll to show, < 0 none
float g_layoutScrollMax = 0;
float g_layoutViewH = 0;

namespace {

float S() { return Scale(); }

std::string U(const std::wstring& w) { return ToUtf8(w); }

std::string Ellipsize(ImFont* font, const std::string& text, float maxW);

bool ComboStrings(const char* id, int& idx, const std::vector<std::string>& names, float width) {
    bool changed = false;
    ImGui::SetNextItemWidth(width);
    // the shown choice is cut with "…" when it does not fit (long window titles, device names)
    const float room = (width > 0 ? width : ImGui::GetContentRegionAvail().x) - ImGui::GetFrameHeight() - ImGui::GetStyle().FramePadding.x * 2;
    const std::string preview = idx >= 0 && idx < (int)names.size() ? Ellipsize(ImGui::GetFont(), names[idx], room) : std::string();
    if (ImGui::BeginCombo(id, preview.c_str())) {
        for (int i = 0; i < (int)names.size(); ++i) {
            const bool sel = i == idx;
            if (ImGui::Selectable(names[i].c_str(), sel)) { idx = i; changed = true; }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

template <typename T>
bool ComboEnum(const char* id, T& value, std::initializer_list<const char*> items, float width) {
    int idx = static_cast<int>(value);
    std::vector<std::string> names(items.begin(), items.end());
    if (ComboStrings(id, idx, names, width)) { value = static_cast<T>(idx); return true; }
    return false;
}

template <typename T>
bool SegmentedEnum(const char* id, T& value, std::initializer_list<const char*> items, float width) {
    int idx = static_cast<int>(value);
    std::vector<const char*> v(items.begin(), items.end());
    if (Segmented(id, &idx, v.data(), static_cast<int>(v.size()), width)) { value = static_cast<T>(idx); return true; }
    return false;
}

std::string Ellipsize(ImFont* font, const std::string& text, float maxW);

// Columns for a grid of items `itemW` wide: as many as fit in the available width, at most `maxCols`.
int FitColumns(int maxCols, float itemW) {
    const float avail = ImGui::GetContentRegionAvail().x;
    return std::clamp(static_cast<int>(avail / std::max(1.0f, itemW)), 1, maxCols);
}

// Next button on the same line when it fits, else on the next line (narrow window or big text).
void SameLineIfFits(const char* label, float width = 0) {
    ImGui::SameLine();
    const float w = width > 0 ? width : ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2;
    if (ImGui::GetContentRegionAvail().x < w) ImGui::NewLine();
}

// Double click on the slider just drawn puts it back to its default value. Returns true when it did.
// Tooltip after a control: double click resets it.
void ResetTip() {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && !ImGui::IsItemActive())
        ImGui::SetTooltip("%s", tr("Doble clic: valor predeterminado", "Double click: default value"));
}

// Double click on the control about to be drawn (a rectangle of `size` at the cursor). Checked BEFORE the
// control: a slider held by the mouse keeps dragging the value back over a reset made after it in the same
// frame, so on a double click the slider is skipped (a dummy of the same size keeps the layout) and the
// value is reset.
bool DoubleClickIn(ImVec2 size) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    return ImGui::IsMouseHoveringRect(p, ImVec2(p.x + size.x, p.y + size.y)) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
}

// Width of the keyboard field next to a slider: room for the widest value plus padding.
float FieldWidth(const char* widest) {
    return ImGui::CalcTextSize(widest).x + ImGui::GetStyle().FramePadding.x * 2 + 6 * S();
}

// Splits a control width (< 0: the available width less |width|, like ImGui) between a slider and its field.
float SliderPart(float width, float fieldW) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float total = width > 0 ? std::min(width, avail) : avail + (width == -FLT_MIN ? 0 : width);
    return std::max(40 * S(), total - fieldW - ImGui::GetStyle().ItemInnerSpacing.x);
}

// Keyboard field for a value: what is typed applies on Enter or when the field loses focus (Esc cancels).
// Whole-number settings (T integral) accept only whole numbers and get the +/- step buttons when `step` > 0.
// Real settings (fps, dB, seconds) accept decimals (29.97, 59.94...). The value being typed lives in the state
// storage so a half-typed number never reaches the setting.
template <typename T>
bool ValueField(const char* id, T& v, T lo, T hi, float w, const char* fmt, int step = 0, int stepFast = 0) {
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID key = ImGui::GetID("##typed");
    const ImGuiID flagKey = key ^ 0x9E3779B9u;
    const bool editing = st->GetBool(flagKey, false);
    if constexpr (std::is_integral<T>::value) {
        // Whole numbers: clamp only when the edit is finished (or a button was pressed), so a half-typed value
        // such as "1" on the way to "120" is not clamped mid-typing.
        int tmp = editing ? st->GetInt(key, static_cast<int>(v)) : static_cast<int>(v);
        // Text field plus optional −/+ buttons (Ctrl = stepFast), like the InputInt they replace.
        const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
        const float btn = ImGui::GetFrameHeight();
        const bool buttons = step > 0;
        ImGui::SetNextItemWidth(buttons ? w - 2 * (btn + spacing) : w);
        const bool changed = ImGui::InputInt(id, &tmp, 0, 0);
        const bool typing = ImGui::IsItemActive();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && !typing)
            ImGui::SetTooltip("%s", tr("Escribe un número entero y pulsa Enter", "Type a whole number and press Enter"));
        bool stepped = false;
        if (buttons) {
            const int delta = ImGui::GetIO().KeyCtrl ? stepFast : step;
            ImGui::SameLine(0, spacing);
            ImGui::PushID(id);
            if (ImGui::Button("-", ImVec2(btn, btn))) { tmp -= delta; stepped = true; }
            ImGui::SameLine(0, spacing);
            if (ImGui::Button("+", ImVec2(btn, btn))) { tmp += delta; stepped = true; }
            ImGui::PopID();
        }
        st->SetBool(flagKey, typing);
        st->SetInt(key, tmp);
        if (!typing && (changed || stepped || editing)) {
            const T nv = static_cast<T>(std::clamp(tmp, static_cast<int>(lo), static_cast<int>(hi)));
            if (nv != v) { v = nv; return true; }
        }
        return false;
    } else {
        float tmp = editing ? st->GetFloat(key, static_cast<float>(v)) : static_cast<float>(v);
        ImGui::SetNextItemWidth(w);
        ImGui::InputFloat(id, &tmp, 0, 0, fmt);
        const bool active = ImGui::IsItemActive();
        st->SetBool(flagKey, active);
        st->SetFloat(key, tmp);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && !active)
            ImGui::SetTooltip("%s", tr("Escribe un valor (decimales con punto, p. ej. 59.94) y pulsa Enter",
                                       "Type a value (decimals with a point, e.g. 59.94) and press Enter"));
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            const double nv = std::clamp(static_cast<double>(tmp), static_cast<double>(lo), static_cast<double>(hi));
            if (nv != static_cast<double>(v)) { v = static_cast<T>(nv); return true; }
        }
        return false;
    }
}

// Frame rates and the like: rounded to thousandths, so typed and dragged values stay exact (59.94, 143.91).
double Thousandths(double x) { return std::round(x * 1000.0) / 1000.0; }

// Slider with a keyboard field on its right; double click on the slider restores the default.
// `width` covers both. Returns true on any change; `committed` (optional) is set only when the change is
// final: the slider released, a value typed, or the default restored (for settings that are costly to apply).
bool SliderI(const char* id, int& v, int lo, int hi, const char* fmt, float width, int def, ImGuiSliderFlags flags = 0,
             bool* committed = nullptr) {
    char widest[16];
    snprintf(widest, sizeof(widest), "%d", std::max(std::abs(lo), std::abs(hi)) * (lo < 0 ? -1 : 1));
    const float fieldW = FieldWidth(widest);
    const float sw = SliderPart(width, fieldW), sh = ImGui::GetFrameHeight();
    ImGui::PushID(id);
    bool changed = false;
    if (DoubleClickIn(ImVec2(sw, sh))) {
        ImGui::Dummy(ImVec2(sw, sh));
        if (v != def) {
            v = def;
            changed = true;
            if (committed) *committed = true;
        }
    } else {
        ImGui::SetNextItemWidth(sw);
        int x = v;
        if (ImGui::SliderInt("##s", &x, lo, hi, fmt, flags | ImGuiSliderFlags_AlwaysClamp)) {
            v = std::clamp(x, lo, hi);
            changed = true;
        }
        if (committed && ImGui::IsItemDeactivatedAfterEdit()) *committed = true;
        ResetTip();
    }
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    if (ValueField("##v", v, lo, hi, fieldW, "%g")) {
        changed = true;
        if (committed) *committed = true;
    }
    ImGui::PopID();
    return changed;
}

bool SliderU(const char* id, uint32_t& v, int lo, int hi, const char* fmt, float width, uint32_t def, bool* committed = nullptr) {
    int x = static_cast<int>(v);
    if (!SliderI(id, x, lo, hi, fmt, width, static_cast<int>(def), 0, committed)) return false;
    v = static_cast<uint32_t>(x);
    return true;
}

// Slider for a real value (frame rates: 29.97, 143.91...) with a keyboard field; double click restores the default.
bool SliderF(const char* id, double& v, double lo, double hi, const char* fmt, float width, double def) {
    char widest[24];
    snprintf(widest, sizeof(widest), "%g", hi);
    const float fieldW = FieldWidth(widest);
    const float sw = SliderPart(width, fieldW), sh = ImGui::GetFrameHeight();
    ImGui::PushID(id);
    bool changed = false;
    if (DoubleClickIn(ImVec2(sw, sh))) {
        ImGui::Dummy(ImVec2(sw, sh));
        if (v != def) {
            v = def;
            changed = true;
        }
    } else {
        ImGui::SetNextItemWidth(sw);
        float x = static_cast<float>(v);
        // The slider moves in whole numbers (easy to drag); decimals (29.97) are typed in the field.
        if (ImGui::SliderFloat("##s", &x, static_cast<float>(lo), static_cast<float>(hi), fmt, ImGuiSliderFlags_AlwaysClamp)) {
            v = std::clamp(std::round(static_cast<double>(x)), lo, hi);
            changed = true;
        }
        ResetTip();
    }
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    float f = static_cast<float>(v);
    if (ValueField("##v", f, static_cast<float>(lo), static_cast<float>(hi), fieldW, "%g")) {
        v = std::clamp(Thousandths(f), lo, hi);
        changed = true;
    }
    ImGui::PopID();
    return changed;
}

// Float drag (seconds and the like) with a keyboard field; double click restores the default.
bool DragF(const char* id, float& v, float speed, float lo, float hi, const char* fmt, float width, float def, const char* fieldFmt = "%.1f") {
    char widest[24];
    snprintf(widest, sizeof(widest), fieldFmt, hi);
    const float fieldW = FieldWidth(widest);
    const float sw = SliderPart(width, fieldW), sh = ImGui::GetFrameHeight();
    ImGui::PushID(id);
    bool changed = false;
    if (DoubleClickIn(ImVec2(sw, sh))) {
        ImGui::Dummy(ImVec2(sw, sh));
        if (v != def) {
            v = def;
            changed = true;
        }
    } else {
        ImGui::SetNextItemWidth(sw);
        if (ImGui::DragFloat("##s", &v, speed, lo, hi, fmt, ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) changed = true;
        ResetTip();
    }
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    if (ValueField("##v", v, lo, hi, fieldW, fieldFmt))
        changed = true;
    ImGui::PopID();
    return changed;
}

bool ColorSwatch(const char* id, const char* label, uint32_t& rgb) {
    float c[3] = {((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f};
    ImGui::PushID(id);
    const bool changed = ImGui::ColorEdit3("##c", c, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
    ImGui::PopID();
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
    if (changed)
        rgb = (static_cast<uint32_t>(std::lround(c[0] * 255)) << 16) | (static_cast<uint32_t>(std::lround(c[1] * 255)) << 8) |
              static_cast<uint32_t>(std::lround(c[2] * 255));
    return changed;
}

std::string FormatTime(double seconds) {
    const long long t = static_cast<long long>(seconds);
    char b[32];
    snprintf(b, sizeof(b), "%02lld:%02lld:%02lld", t / 3600, (t / 60) % 60, t % 60);
    return b;
}

std::string SourceLabel(const AudioSourceConfig& c) {
    auto find = [](const std::vector<AudioDeviceInfo>& list, const std::wstring& id) -> std::string {
        for (const auto& d : list)
            if (d.id == id) return U(d.name);
        return tr("(dispositivo no conectado)", "(device not connected)");
    };
    switch (c.kind) {
        case AudioSourceKind::Output: return c.deviceId.empty() ? tr("Salida predeterminada", "Default output") : find(g.renders, c.deviceId);
        case AudioSourceKind::Input:  return c.deviceId.empty() ? tr("Micrófono predeterminado", "Default microphone") : find(g.captures, c.deviceId);
        default:                      return c.deviceId.empty() ? tr("App de la ventana capturada", "App of the captured window") : U(c.deviceId);
    }
}

std::string KindLabel(AudioSourceKind k) {
    switch (k) {
        case AudioSourceKind::Output: return std::string(ICON_VOLUME "  ") + tr("Salida (lo que suena)", "Output (what plays)");
        case AudioSourceKind::Input:  return std::string(ICON_MIC "  ") + tr("Entrada", "Input");
        default:                      return std::string(ICON_APP "  ") + tr("Aplicación", "Application");
    }
}

std::wstring MixerSignature() {
    std::wstring sig = std::to_wstring(g.s.audioChannels) + L"|";
    for (const auto& a : g.s.audioSources) sig += std::to_wstring((int)a.kind) + L":" + a.deviceId + L";";
    if (g.s.captureMode == CaptureMode::Window) sig += L"w:" + g.s.windowExe;
    return sig;
}

DWORD CapturedWindowPid() {
    if (g.s.captureMode != CaptureMode::Window) return 0;
    if (HWND h = FindCaptureWindow(g.s.windowExe, g.s.windowTitle)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        return pid;
    }
    return 0;
}

const char* CodecName(VideoCodec c) { return c == VideoCodec::H264 ? "H.264" : c == VideoCodec::AV1 ? "AV1" : "HEVC"; }

const char* AudioFileName(AudioFileFormat f) {
    switch (f) {
        case AudioFileFormat::M4A_AAC:  return "M4A (AAC)";
        case AudioFileFormat::M4A_ALAC: return tr("M4A (ALAC, sin pérdidas)", "M4A (ALAC, lossless)");
        case AudioFileFormat::FLAC:     return tr("FLAC (sin pérdidas)", "FLAC (lossless)");
        case AudioFileFormat::WAV:      return tr("WAV (PCM sin comprimir)", "WAV (uncompressed PCM)");
        case AudioFileFormat::AC3:      return "AC-3 (Dolby Digital)";
        default:                        return "MP3 (320 kbit/s)";
    }
}

void ScreenshotFeedback() {
    if (g.shotPending || g.shotJob.valid()) {
        ImGui::TextDisabled("%s", tr("Capturando…", "Capturing…"));
    } else if (!g.shotMessage.empty() && ImGui::GetTime() - g.shotMessageTime < 8.0) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled(ICON_CAMERA "  %s", g.shotMessage.c_str());
        ImGui::PopTextWrapPos();
    }
}

// Row with a "Restart as administrator" button, for options that need it; nothing when OpenREC already runs
// elevated. Separator above it when `separator`.
void AdminRestartRow(const char* title, const char* desc, float s, bool separator = true) {
    if (IsElevated()) return;
    if (separator) RowSeparator();
    const float w = std::max(290 * s, ImGui::CalcTextSize(tr(ICON_SHIELD "  Reiniciar como administrador", ICON_SHIELD "  Restart as administrator")).x +
                                          ImGui::GetStyle().FramePadding.x * 2 + 8 * s);
    BeginRow(ICON_SHIELD, title, desc, w);
    const bool recording = g.rec.IsRecording(), pending = g.restartPending;
    ImGui::BeginDisabled(recording || pending);
    if (ImGui::Button(pending ? tr("Esperando permiso…", "Waiting for permission…")
                              : tr(ICON_SHIELD "  Reiniciar como administrador", ICON_SHIELD "  Restart as administrator"),
                      ImVec2(RowControlWidth(), 0)))
        RestartAsAdmin();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", recording ? tr("Detén la grabación primero.", "Stop the recording first.")
                                          : tr("Windows pide permiso (UAC); OpenREC se vuelve a abrir en esta misma página con tus ajustes.",
                                               "Windows asks for permission (UAC); OpenREC opens again on this same page with your settings."));
    EndRow();
}

// Corner of a panel, or "custom" after it was dragged; "reset" puts it back in its corner.
void PlacementRow(const char* id, PanelPlacement& p, float s) {
    BeginRow(nullptr, tr("Posición", "Position"),
             p.custom ? tr("Colocado a mano en pantalla. Elige una esquina para volver a anclarlo.",
                           "Placed by hand on screen. Pick a corner to anchor it again.")
                      : tr("Esquina de la pantalla (y del vídeo).", "Corner of the screen (and of the video)."),
             240 * s);
    std::vector<std::string> names{tr("Arriba a la izquierda", "Top left"), tr("Arriba a la derecha", "Top right"),
                                   tr("Abajo a la izquierda", "Bottom left"), tr("Abajo a la derecha", "Bottom right")};
    int idx = static_cast<int>(p.corner);
    if (p.custom) {
        names.push_back(tr("Personalizada", "Custom"));
        idx = 4;
    }
    if (ComboStrings(id, idx, names, 240 * s) && idx < 4) {
        p.corner = static_cast<OverlayCorner>(idx);
        p.custom = false;
    }
    EndRow();
}

void EditPanelsRow(float s) {
    BeginRow(ICON_EDIT, tr("Mover y redimensionar en pantalla", "Move and resize on screen"),
             tr("Arrastra el panel para moverlo; el borde derecho cambia el ancho y la esquina inferior derecha, la escala.",
                "Drag a panel to move it; its right edge changes the width and the bottom-right corner the scale."),
             44 * s);
    Toggle("##edit", &g.editPanels);
    EndRow();
}

// ------------------------------------------------------------------ Record page

// ------------------------------------------------------------------ shared rows
// Rows shown both on the Record page (the A-to-B flow) and on the page that owns the setting.

void OutputFolderRow(float s) {
    BeginRow(ICON_FOLDER, tr("Carpeta de salida", "Output folder"), U(g.s.ResolvedOutputDir()).c_str(), 250 * s);
    ImGui::BeginDisabled(g.rec.IsRecording());
    if (ImGui::Button(tr("Cambiar…", "Change…"), ImVec2(120 * s, 0))) {
        std::wstring picked;
        if (PickFolder(picked)) { g.s.outputDir = picked; g.s.Save(); }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Abrir", "Open"), ImVec2(-FLT_MIN, 0)))
        ShellExecuteW(g.hwnd, L"open", g.s.ResolvedOutputDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    EndRow();
}

void ContainerRow(float s) {
    BeginRow(nullptr, tr("Contenedor", "Container"),
             tr("MP4 fragmentado sigue siendo reproducible si el equipo se apaga a mitad de grabación. MPEG-PS (.mpg) también se lee tras un corte y lleva una sola pista de audio (la mezcla).",
                "Fragmented MP4 stays playable if the computer dies mid-recording. MPEG-PS (.mpg) is also readable after a crash and carries a single audio track (the mix)."),
             260 * s);
    ComboEnum("##cont", g.s.container,
              {"MP4", tr("MP4 fragmentado (a prueba de cortes)", "Fragmented MP4 (crash-safe)"), "MPEG-PS (.mpg)", "MKV (Matroska)", "MOV (QuickTime)",
               "AVI", "WebM"}, 260 * s);
    EndRow();
    if (g.s.container == Container::MKV || g.s.container == Container::MOV || g.s.container == Container::AVI ||
        g.s.container == Container::WebM) {
        const bool missing = !FfmpegAvailable();
        ImGui::TextColored(missing ? T.danger : T.warning, ICON_INFO "  %s",
                           missing ? tr("Falta ffmpeg.exe junto a OpenREC.exe: no se puede grabar en este formato.",
                                        "ffmpeg.exe is missing next to OpenREC.exe: this format cannot be recorded.")
                           : g.s.container == Container::WebM
                               ? tr("WebM: ffmpeg re-codifica el vídeo a VP9 al terminar la grabación (lento en vídeos largos).",
                                    "WebM: ffmpeg re-encodes the video to VP9 when the recording stops (slow for long videos).")
                               : g.s.container == Container::AVI && g.s.codec != VideoCodec::H264
                                   ? tr("AVI: solo admite H.264, así que el vídeo se re-codifica a H.264 al terminar.",
                                        "AVI only takes H.264, so the video is re-encoded to H.264 when the recording stops.")
                                   : tr("Se graba en MP4 y ffmpeg lo convierte al terminar la grabación.",
                                        "Recorded as MP4, and ffmpeg converts it when the recording stops."));
    }
    if (g.s.container == Container::MP4) {
        BeginRow(nullptr, tr("Inicio rápido (faststart)", "Fast start (faststart)"),
                 tr("El índice del MP4 va al principio: el vídeo empieza a reproducirse mientras se descarga o se sube (web, mensajería). Sin efecto en MP4 fragmentado.",
                    "The MP4 index goes at the start: the video plays while it downloads or uploads (web, messaging). No effect on fragmented MP4."),
                 44 * s);
        if (Toggle("##faststart", &g.s.faststart)) g.s.Save();
        EndRow();
    }
    if (g.s.container == Container::FragmentedMP4 && g.s.codec != VideoCodec::H264)
        ImGui::TextColored(T.warning, ICON_INFO "  %s",
                           g.s.codec == VideoCodec::HEVC
                               ? tr("Windows solo escribe MP4 fragmentado con H.264: con HEVC se usará MPEG-PS (también a prueba de cortes).",
                                    "Windows only writes fragmented MP4 with H.264: HEVC will use MPEG-PS (also crash-safe).")
                               : tr("Windows solo escribe MP4 fragmentado con H.264: con AV1 se usará MP4 normal.",
                                    "Windows only writes fragmented MP4 with H.264: AV1 will use a regular MP4."));
}

void AudioFileRow(float s) {
    BeginRow(ICON_MIC, tr("Archivo de solo audio", "Audio-only file"),
             tr("Formato al grabar \"Solo audio\". M4A guarda todas las pistas en un archivo; los demás, un archivo por pista.",
                "Format when recording \"Audio only\". M4A keeps every track in one file; the others write one file per track."),
             300 * s);
    ComboEnum("##afile", g.s.audioFile,
              {AudioFileName(AudioFileFormat::M4A_AAC), AudioFileName(AudioFileFormat::M4A_ALAC), AudioFileName(AudioFileFormat::FLAC),
               AudioFileName(AudioFileFormat::WAV), AudioFileName(AudioFileFormat::MP3), AudioFileName(AudioFileFormat::AC3)},
              300 * s);
    EndRow();
}

void AudioCodecRow(float s) {
    BeginRow(nullptr, tr("Códec de audio del vídeo", "Audio codec of the video"),
             tr("FLAC y ALAC son sin pérdidas. AC-3 (Dolby Digital) llega a 5.1 y lo leen receptores AV y TV. 48 kHz.",
                "FLAC and ALAC are lossless. AC-3 (Dolby Digital) goes up to 5.1 and plays on AV receivers and TVs. 48 kHz."),
             300 * s);
    ComboEnum("##acodec", g.s.audioCodec,
              {"AAC", tr("FLAC (sin pérdidas)", "FLAC (lossless)"), tr("ALAC (sin pérdidas)", "ALAC (lossless)"), "AC-3 (Dolby Digital)",
               "MP3"}, 300 * s);
    EndRow();
    if (g.s.audioCodec == AudioCodec::MP3)
        ImGui::TextColored(T.warning, ICON_INFO "  %s",
                           tr("MP3 lo codifica ffmpeg al terminar la grabación (estéreo, la tasa es la del AAC).",
                              "ffmpeg encodes MP3 when the recording stops (stereo; the bitrate is the AAC one)."));
}

// AC-3 bitrate picker: 0 = automatic (192 kbit/s stereo, 448 for 5.1).
void Ac3BitrateRow(const char* id, uint32_t& kbps, bool disabled, float s) {
    BeginRow(nullptr, tr("Tasa AC-3", "AC-3 bitrate"),
             tr("Hasta 5.1: el 7.1 se graba o exporta en 5.1 (para conservarlo usa WAV o FLAC). Windows codifica mono/estéreo y Aften el multicanal.",
                "Up to 5.1: 7.1 is recorded or exported as 5.1 (use WAV or FLAC to keep it). Windows encodes mono/stereo, Aften multichannel."),
             300 * s);
    ImGui::BeginDisabled(disabled);
    static const uint32_t rates[] = {0, 192, 256, 384, 448, 640};
    int idx = 0;
    for (int i = 0; i < 6; ++i)
        if (rates[i] == kbps) idx = i;
    const std::vector<std::string> names{tr("Automático (según canales)", "Automatic (by channels)"), "192 kbit/s", "256 kbit/s",
                                         "384 kbit/s", "448 kbit/s", "640 kbit/s"};
    if (ComboStrings(id, idx, names, 300 * s)) kbps = rates[idx];
    ImGui::EndDisabled();
    EndRow();
}

void ChannelsRow(float s) {
    BeginRow(ICON_VOLUME, tr("Canales", "Channels"),
             tr("Cada fuente se mezcla a esta disposición (Windows hace el up/down-mix de cada dispositivo).",
                "Every source is mixed to this layout (Windows up/down-mixes each device)."),
             330 * s);
    int li = g.s.audioChannels == 6 ? 1 : g.s.audioChannels == 8 ? 2 : 0;
    const char* layouts[] = {tr("Estéreo", "Stereo"), "5.1", "7.1"};
    static const uint32_t layoutValues[] = {2, 6, 8};
    if (Segmented("ch", &li, layouts, 3, 330 * s)) g.s.audioChannels = layoutValues[li];
    EndRow();
}

void TracksRow(float s) {
    BeginRow(ICON_MIXER, tr("Pistas de audio del vídeo", "Audio tracks of the video"),
             tr("Con una pista por fuente, micrófono y juego quedan separados para editarlos por su cuenta (OBS, Premiere, DaVinci).",
                "With one track per source, microphone and game stay apart so they can be edited separately (OBS, Premiere, DaVinci)."),
             300 * s);
    ComboEnum("##tracks", g.s.audioTracks,
              {tr("Solo la mezcla", "Mix only"), tr("Mezcla + una pista por fuente", "Mix + one track per source"),
               tr("Una pista por fuente (sin mezcla)", "One track per source (no mix)")},
              300 * s);
    EndRow();
}

const char* CursorModeText(CursorMode m) {
    switch (m) {
        case CursorMode::Show: return tr("El puntero tal como lo dibuja Windows.", "The pointer as Windows draws it.");
        case CursorMode::Hide: return tr("Sin puntero (ideal para juegos y presentaciones limpias).", "No pointer (good for games and clean presentations).");
        case CursorMode::Highlight:
            return tr("Puntero con un halo suave, y el efecto de clic elegido en cada pulsación.",
                      "Pointer with a soft halo, and the chosen click effect on every press.");
        default: return tr("Sin puntero: solo se ven las pulsaciones, con el efecto de clic elegido (p. ej. el toque de Android).",
                           "No pointer: only the presses show, with the chosen click effect (e.g. the Android touch).");
    }
}

void CursorModeControl(float width) {
    SegmentedEnum("cur", g.s.cursor,
                  {tr("Mostrar", "Show"), tr("Ocultar", "Hide"), tr("Resaltar + clics", "Highlight + clicks"), tr("Solo clics", "Clicks only")}, width);
}

const char* ClickEffectText(ClickEffect e) {
    switch (e) {
        case ClickEffect::Touch:
            return tr("Como \"mostrar toques\" de Android: un círculo translúcido bajo el puntero mientras el botón está pulsado; sigue al arrastrar.",
                      "Like Android's \"show taps\": a translucent disc under the pointer while the button is held; it follows drags.");
        case ClickEffect::Ripple:
            return tr("Gota de agua: ondas que se abren desde el clic (izquierdo rojizo, derecho azulado, central verdoso).",
                      "Water drop: waves spreading from the click (left reddish, right bluish, middle greenish).");
        default:
            return tr("Un anillo de color por clic (izquierdo rojo, derecho azul, central verde).",
                      "A coloured ring per click (left red, right blue, middle green).");
    }
}

// Click effect selector with a small area to try it: clicks inside it play the effect.
void ClickEffectRow(float s, bool compact) {
    const bool applies = g.s.cursor == CursorMode::Highlight || g.s.cursor == CursorMode::ClicksOnly;
    BeginRow(nullptr, tr("Efecto de los clics", "Click effect"),
             applies ? ClickEffectText(g.s.clickEffect)
                     : tr("Se usa con \"Resaltar + clics\" y \"Solo clics\".", "Used with \"Highlight + clicks\" and \"Clicks only\"."),
             compact ? 440 * s : 360 * s);
    SegmentedEnum("clickfx", g.s.clickEffect, {tr("Anillos", "Rings"), tr("Toque", "Touch"), tr("Gota de agua", "Water drop")},
                  compact ? 440 * s : 360 * s);
    EndRow();
    if (compact) return;

    // try-it area (dark, like a video frame)
    struct Press { ImVec2 p; double t; int button; };
    static std::vector<Press> presses;
    const float h = 120 * s;
    ImGui::Dummy(ImVec2(0, 4 * s));
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::InvisibleButton("##clickfxtry", ImVec2(w, h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    const double now = ImGui::GetTime();
    if (hovered)
        for (int b = 0; b < 3; ++b)
            if (ImGui::IsMouseClicked(b)) presses.push_back({ImGui::GetMousePos(), now, b});
    std::erase_if(presses, [&](const Press& p) { return now - p.t > kClickEffectMs / 1000.0; });
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(a.x + w, a.y + h);
    dl->AddRectFilled(a, b, IM_COL32(24, 25, 28, 255), 8 * s);
    dl->PushClipRect(a, b, true);
    const char* hint = tr("Haz clic aquí para probarlo (izquierdo, derecho o central; mantén pulsado y arrastra)",
                          "Click here to try it (left, right or middle; hold and drag)");
    const float wrapW = w - 24 * s;   // narrow window or big text: the hint takes several lines
    const ImVec2 ts = ImGui::CalcTextSize(hint, nullptr, false, wrapW);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(a.x + (w - ts.x) / 2, a.y + (h - ts.y) / 2), IM_COL32(120, 122, 128, 255),
                hint, nullptr, wrapW);
    const float k = 0.85f * s;
    auto col = [](uint32_t rgb, float alpha) {
        return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255));
    };
    std::vector<EffectCircle> circles;
    auto paint = [&](ImVec2 p) {
        for (const auto& c : circles) {
            if (c.stroke > 0) dl->AddCircle(p, c.r * k, col(c.rgb, c.alpha), 48, c.stroke * k);
            else dl->AddCircleFilled(p, c.r * k, col(c.rgb, c.alpha), 48);
        }
        circles.clear();
    };
    bool anyHeld = false;
    for (size_t i = 0; i < presses.size(); ++i) {
        const Press& p = presses[i];
        bool newest = true;
        for (size_t j = i + 1; j < presses.size(); ++j) newest &= presses[j].button != p.button;
        const bool held = active && newest && ImGui::IsMouseDown(p.button);
        anyHeld |= held;
        ClickEffectCircles(g.s.clickEffect, p.button, static_cast<float>((now - p.t) * 1000.0), held, circles);
        paint(p.p);
    }
    if (g.s.clickEffect == ClickEffect::Touch && anyHeld) {
        TouchHeldCircles(circles);
        paint(ImGui::GetMousePos());
    }
    dl->PopClipRect();
}

// A right-aligned "Settings →" link at the end of a section title line.
bool MoreLink(const char* id, const char* label) {
    ImGui::PushID(id);
    const std::string text = std::string(label) + "  \xE2\x86\x92";   // →
    const float w = ImGui::CalcTextSize(text.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - w);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    const bool clicked = ImGui::SmallButton(text.c_str());
    ImGui::PopStyleColor();
    ImGui::PopID();
    return clicked;
}

template <typename V>   // not T: that is the theme
bool ValueChips(const char* id, V& v, const std::vector<std::pair<V, std::string>>& items, float width, int perRow = 0,
                const std::vector<bool>* dim = nullptr, const std::vector<std::string>* tips = nullptr) {
    const int n = static_cast<int>(items.size());
    width = std::min(width, ImGui::GetContentRegionAvail().x);
    // Fewer chips per line when their labels would not fit (narrow window, big text), in balanced lines.
    const float sp = ImGui::GetStyle().ItemSpacing.x;
    float widest = 0;
    for (const auto& it : items) widest = std::max(widest, ImGui::CalcTextSize(it.second.c_str()).x);
    const float need = widest + ImGui::GetStyle().FramePadding.x * 2;
    int cols = perRow > 0 ? perRow : n;
    while (cols > 1 && (width - (cols - 1) * sp) / cols < need) --cols;
    if (cols < (perRow > 0 ? perRow : n)) cols = (n + (n + cols - 1) / cols - 1) / ((n + cols - 1) / cols);
    const float w = (width - (cols - 1) * sp) / cols;
    bool changed = false;
    ImGui::PushID(id);
    for (int i = 0; i < n; ++i) {
        if (i % cols) ImGui::SameLine();
        const bool sel = v == items[i].first;
        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, T.accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, T.accentHover);
            ImGui::PushStyleColor(ImGuiCol_Text, T.accentText);
        }
        const bool faint = !sel && dim && i < static_cast<int>(dim->size()) && (*dim)[i];
        if (faint) ImGui::PushStyleColor(ImGuiCol_Text, T.textFaint);
        ImGui::PushID(i);
        if (ImGui::Button(items[i].second.c_str(), ImVec2(w, 0)) && !sel) {
            v = items[i].first;
            changed = true;
        }
        if (tips && i < static_cast<int>(tips->size()) && !(*tips)[i].empty() && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", (*tips)[i].c_str());
        ImGui::PopID();
        if (faint) ImGui::PopStyleColor();
        if (sel) ImGui::PopStyleColor(3);
    }
    ImGui::PopID();
    return changed;
}

void PictureRows(float s, bool vsyncRow);
void ColorRows(const DisplayInfo* disp);

// Floating recording bar on / off and over full-screen games (Recording page and Settings).
void ControlBarRows() {
    const float s = S();
    BeginRow(ICON_RECORD, tr("Barra flotante al grabar", "Floating bar while recording"),
             tr("Tiempo, pausa y detener, más tus accesos rápidos. Nunca aparece en la grabación.",
                "Time, pause and stop, plus your quick actions. It never shows in the recording."),
             44 * s);
    if (Toggle("##bar", &g.s.controlBar)) g.s.Save();
    EndRow();
    RowSeparator();
    {
        const std::string desc =
            std::string(tr("La barra y el aviso de grabación guardada se muestran también con un juego en pantalla completa "
                           "delante (sin Alt+Tab). Nunca salen en la grabación, pero mientras se ven el juego pierde G-Sync / "
                           "FreeSync. Sin esto se apartan, y el atajo ",
                           "The bar and the recording-saved notice show also with a full-screen game in front (no Alt+Tab). "
                           "They never show in the recording, but while they are on screen the game loses G-Sync / FreeSync. "
                           "Without this they step aside, and the shortcut ")) +
            (g.s.hotkeys[kHkControlBar].vk ? HotkeyText(g.s.hotkeys[kHkControlBar]) : std::string(tr("(sin asignar)", "(unassigned)"))) +
            tr(" la muestra u oculta igual.", " shows or hides it anyway.");
        BeginRow(ICON_BOLT, tr("Sobre juegos en pantalla completa", "Over full-screen games"), desc.c_str(), 44 * s);
        if (Toggle("##barovergames", &g.s.controlsOverGames)) g.s.Save();
        EndRow();
    }
}

void PageRecord() {
    const float s = S();
    const bool recording = g.rec.IsRecording();
    const bool paused = g.rec.IsPaused();

    BeginCard("hero");
    const float heroX0 = ImGui::GetCursorPosX(), heroW = ImGui::GetContentRegionAvail().x;
    if (recording) {
        const RecorderStats st = g.rec.Stats();
        ImGui::PushFont(fontTitle);
        ImGui::PushStyleColor(ImGuiCol_Text, paused ? T.warning : T.danger);
        ImGui::TextUnformatted(paused ? ICON_PAUSE : "\xE2\x97\x8F");   // ● U+25CF
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextUnformatted(FormatTime(st.seconds).c_str());
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16 * s);
        ImGui::BeginGroup();
        ImGui::TextUnformatted(paused ? tr("En pausa", "Paused") : tr("Grabando", "Recording"));
        ImGui::TextDisabled("%s", U(st.source).c_str());
        ImGui::EndGroup();

        const float bw = 150 * s, sw = 44 * s;
        ImGui::SameLine(heroX0 + heroW - (2 * bw + sw + 16 * s));
        if (ImGui::Button(ICON_CAMERA "##shot", ImVec2(sw, 36 * s))) TakeScreenshotNow();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Captura de pantalla", "Screenshot"));
        ImGui::SameLine();
        const std::string pauseLabel = paused ? std::string(ICON_PLAY "  ") + tr("Reanudar", "Resume") : std::string(ICON_PAUSE "  ") + tr("Pausar", "Pause");
        if (ImGui::Button(pauseLabel.c_str(), ImVec2(bw, 36 * s))) TogglePause();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, T.danger);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(T.danger.x, T.danger.y, T.danger.z, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        if (ImGui::Button((std::string(ICON_STOP "  ") + tr("Detener", "Stop")).c_str(), ImVec2(bw, 36 * s))) StartOrStop();
        ImGui::PopStyleColor(3);

        RowSeparator();
        if (st.width) {
            ImGui::TextDisabled("%s  ·  %s  ·  %u×%u @ %s fps%s", U(st.encoder).c_str(), U(ToString(st.path)).c_str(), st.width,
                                st.height, RateText(st.fps).c_str(), st.hdr10 ? "  ·  HDR10" : st.tenBit ? "  ·  10-bit" : "");
            ImGui::TextDisabled(tr("%llu fotogramas  ·  %llu descartados  ·  %.2f ms/fotograma (máx %.1f)",
                                   "%llu frames  ·  %llu dropped  ·  %.2f ms/frame (max %.1f)"),
                                (unsigned long long)st.framesMuxed, (unsigned long long)st.framesDropped, st.avgFrameMs, st.maxFrameMs);
        }
        if (st.audioChannels)
            ImGui::TextDisabled(tr("Audio: %u canales", "Audio: %u channels"), st.audioChannels);
    } else if (g.countdownActive) {
        ImGui::PushFont(fontTitle);
        ImGui::PushStyleColor(ImGuiCol_Text, T.danger);
        ImGui::Text(ICON_TIMER "  %d", static_cast<int>(std::ceil(CountdownLeft())));
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16 * s);
        ImGui::BeginGroup();
        ImGui::TextUnformatted(tr("La grabación empieza enseguida", "The recording starts in a moment"));
        ImGui::TextDisabled(tr("La cuenta se ve sobre lo que vas a grabar, pero no sale en el vídeo. %s la cancela.",
                               "The countdown shows over what is about to be recorded, but not in the video. %s cancels it."),
                            HotkeyText(g.s.hotkeys[kHkToggle]).c_str());
        ImGui::EndGroup();
        ImGui::Dummy(ImVec2(0, 6 * s));
        if (ImGui::Button((std::string(ICON_STOP "  ") + tr("Cancelar", "Cancel")).c_str(), ImVec2(200 * s, 42 * s))) CancelCountdown();
    } else {
        ImGui::PushFont(fontSubtitle);
        ImGui::TextUnformatted(tr("Listo para grabar", "Ready to record"));
        ImGui::PopFont();
        ImGui::TextDisabled(tr("Iniciar/detener: %s  ·  Pausa: %s  ·  Captura: %s", "Start/stop: %s  ·  Pause: %s  ·  Screenshot: %s"),
                            HotkeyText(g.s.hotkeys[kHkToggle]).c_str(), HotkeyText(g.s.hotkeys[kHkPause]).c_str(),
                            HotkeyText(g.s.hotkeys[kHkScreenshot]).c_str());
        ImGui::Dummy(ImVec2(0, 6 * s));
        ImGui::BeginDisabled(Probing());
        const std::string startLabel =
            Probing() ? std::string(tr("Probando codificadores…", "Testing encoders…"))
                      : std::string(ICON_RECORD "   ") + (g.s.recordKind == RecordKind::AudioOnly ? tr("Grabar audio", "Record audio")
                                                                                                  : tr("Iniciar grabación", "Start recording")) +
                            (g.s.countdown ? "  (" + std::to_string(g.s.countdown) + " s)" : std::string());
        if (AccentButton(startLabel.c_str(), ImVec2(260 * s, 42 * s))) StartOrStop();
        ImGui::EndDisabled();
        const std::string shotLabel = std::string(ICON_CAMERA "  ") + tr("Captura", "Screenshot");
        SameLineIfFits(shotLabel.c_str());
        if (ImGui::Button(shotLabel.c_str(), ImVec2(0, 42 * s))) TakeScreenshotNow();
        const std::string folderLabel = std::string(ICON_FOLDER "  ") + tr("Abrir carpeta", "Open folder");
        SameLineIfFits(folderLabel.c_str());
        if (ImGui::Button(folderLabel.c_str(), ImVec2(0, 42 * s)))
            ShellExecuteW(g.hwnd, L"open", g.s.ResolvedOutputDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ScreenshotFeedback();
    const std::string status = U(g.rec.LastStatus());
    const std::string captureNote = recording ? U(g.rec.CaptureNote()) : std::string();
    if (!captureNote.empty() && captureNote != status) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled(ICON_BOLT "  %s", captureNote.c_str());
        ImGui::PopTextWrapPos();
    }
    if (!status.empty() && !(recording && status.rfind("Recording", 0) == 0)) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", status.c_str());
        ImGui::PopTextWrapPos();
    }
    if (!g.lastError.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(T.danger, ICON_WARNING "  %s", g.lastError.c_str());
        ImGui::PopTextWrapPos();
    }
    EndCard();

    const bool video = HasVideo(g.s.recordKind), withAudio = HasAudio(g.s.recordKind);
    int step = 1;   // section numbers follow what is shown
    auto stepTitle = [&](const char* es, const char* en) { return std::to_string(step++) + " · " + tr(es, en); };
    Section(stepTitle("Qué grabar", "What to record").c_str());
    ImGui::BeginDisabled(recording);
    BeginCard("kind");
    {
        const char* desc = g.s.recordKind == RecordKind::VideoOnly
                               ? tr("Solo vídeo: el archivo no lleva ninguna pista de audio (no se abre el mezclador).",
                                    "Video only: the file has no audio track at all (the mixer is not opened).")
                           : g.s.recordKind == RecordKind::AudioOnly
                               ? tr("Solo audio graba las fuentes del mezclador (micrófono, juego, apps) sin vídeo.",
                                    "Audio only records the mixer sources (microphone, game, apps) without video.")
                               : tr("Vídeo con el sonido de las fuentes del mezclador.", "Video with the sound of the mixer sources.");
        BeginRow(ICON_RECORD, tr("Tipo de grabación", "Recording type"), desc, 450 * s);
        // shown as Video | Video only | Audio only
        static const RecordKind order[] = {RecordKind::Video, RecordKind::VideoOnly, RecordKind::AudioOnly};
        const std::string k0 = std::string(ICON_VIDEO "  ") + tr("Vídeo", "Video");
        const std::string k1 = std::string(ICON_MUTE "  ") + tr("Solo vídeo", "Video only");
        const std::string k2 = std::string(ICON_MIC "  ") + tr("Solo audio", "Audio only");
        const char* kinds[] = {k0.c_str(), k1.c_str(), k2.c_str()};
        int kind = 0;
        for (int i = 0; i < 3; ++i)
            if (order[i] == g.s.recordKind) kind = i;
        if (Segmented("kind", &kind, kinds, 3, 450 * s)) g.s.recordKind = order[kind];
        EndRow();
    }
    EndCard();

    if (video) {
        BeginCard("source");
        int mode = static_cast<int>(g.s.captureMode);
        const std::string m0 = std::string(ICON_MONITOR "  ") + tr("Pantalla completa", "Full screen");
        const std::string m1 = std::string(ICON_WINDOW "  ") + tr("Una ventana", "A window");
        const char* modes[] = {m0.c_str(), m1.c_str()};
        if (Segmented("mode", &mode, modes, 2, 420 * s)) {
            g.s.captureMode = static_cast<CaptureMode>(mode);
            if (g.s.captureMode == CaptureMode::Window) RefreshWindows();
        }
        ImGui::Dummy(ImVec2(0, 2 * s));
        if (g.s.captureMode == CaptureMode::Display) {
            std::vector<std::string> names;
            for (const auto& d : g.displays)
                names.push_back(U(d.name).substr(4) + "   " + std::to_string(d.width) + "×" + std::to_string(d.height) + " @ " +
                                std::to_string(d.refreshHz) + " Hz" + (d.hdr ? "   HDR" : "") + "   ·   " + U(d.adapterName));
            int m = static_cast<int>(g.s.monitorIndex);
            if (!names.empty() && ComboStrings("##display", m, names, -FLT_MIN)) g.s.monitorIndex = m;
            ImGui::TextDisabled("%s", tr("Todo lo que se ve en el monitor, incluidos overlays como RTSS, FrameView o Steam.",
                                         "Everything on the monitor, including overlays such as RTSS, FrameView or Steam."));
        } else {
            if (!WindowCaptureSupported())
                ImGui::TextColored(T.warning, "%s", tr("La captura de ventanas necesita Windows 10 1903 o posterior.",
                                                      "Window capture needs Windows 10 1903 or later."));
            ImGui::TextDisabled("%s", tr("Solo esa ventana, aunque otra la tape. Los overlays dibujados dentro del juego se incluyen.",
                                         "Only that window, even when covered. Overlays drawn inside the game are included."));
            static double lastRefresh = 0;
            if (ImGui::GetTime() - lastRefresh > 3.0) { RefreshWindows(); lastRefresh = ImGui::GetTime(); }
            // Window list: rows drawn by hand (icon tile, title, exe, check) so the highlight covers the
            // whole row and never overlaps the text.
            ImGui::PushStyleColor(ImGuiCol_ChildBg, T.dark ? ImVec4(0, 0, 0, 0.22f) : ImVec4(0, 0, 0, 0.04f));
            ImGui::PushStyleColor(ImGuiCol_Border, T.cardBorder);
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6 * s);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * s, 6 * s));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 3 * s));
            ImGui::BeginChild("wins", ImVec2(-FLT_MIN, 236 * s), ImGuiChildFlags_Borders);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float rowH = std::max(46 * s, fontBody->FontSize + fontSmall->FontSize + 14 * s);   // taller with bigger text
            for (const auto& w : g.windows) {
                const bool sel = _wcsicmp(w.exe.c_str(), g.s.windowExe.c_str()) == 0 && w.title == g.s.windowTitle;
                ImGui::PushID(w.hwnd);
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                if (ImGui::InvisibleButton("##w", ImVec2(rw, rowH))) {
                    g.s.windowExe = w.exe;
                    g.s.windowTitle = w.title;
                }
                const bool hot = ImGui::IsItemHovered();
                const ImVec2 p1(p0.x + rw, p0.y + rowH);
                if (sel) {
                    dl->AddRectFilled(p0, p1, Col(T.accent, 0.22f), 5 * s);
                    dl->AddRect(p0, p1, Col(T.accent, 0.65f), 5 * s, 0, 1.0f * s);
                    dl->AddRectFilled(ImVec2(p0.x + 2 * s, p0.y + 10 * s), ImVec2(p0.x + 5 * s, p1.y - 10 * s), Col(T.accent), 2 * s);
                } else if (hot) {
                    dl->AddRectFilled(p0, p1, Col(T.controlHover), 5 * s);
                }
                // icon tile
                const float tile = 30 * s;
                const ImVec2 t0(p0.x + 12 * s, p0.y + (rowH - tile) * 0.5f);
                dl->AddRectFilled(t0, ImVec2(t0.x + tile, t0.y + tile), Col(sel ? T.accent : T.control, sel ? 0.9f : 1.0f), 6 * s);
                {
                    ImFont* f = fontBody;
                    const float fs = ImGui::GetFontSize();
                    const ImVec2 isz = f->CalcTextSizeA(fs, FLT_MAX, 0, ICON_WINDOW);
                    dl->AddText(f, fs, ImVec2(t0.x + (tile - isz.x) * 0.5f, t0.y + (tile - isz.y) * 0.5f),
                                Col(sel ? T.accentText : T.text), ICON_WINDOW);
                }
                // title and exe, cut with "…" before the check mark
                const float tx = t0.x + tile + 12 * s;
                const float right = p1.x - (sel ? 34 * s : 12 * s);
                const std::string title = U(w.title), exe = U(w.exe);
                const float lineGap = 2 * s;
                const float h1 = fontBody->FontSize, h2 = fontSmall->FontSize;
                const float ty = p0.y + (rowH - h1 - h2 - lineGap) * 0.5f;
                dl->PushClipRect(ImVec2(tx, p0.y), ImVec2(right, p1.y), true);
                dl->AddText(fontBody, h1, ImVec2(tx, ty), Col(T.text), Ellipsize(fontBody, title, right - tx).c_str());
                dl->AddText(fontSmall, h2, ImVec2(tx, ty + h1 + lineGap), Col(T.textDim), Ellipsize(fontSmall, exe, right - tx).c_str());
                dl->PopClipRect();
                if (fontBody->CalcTextSizeA(h1, FLT_MAX, 0, title.c_str()).x > right - tx && hot)
                    ImGui::SetTooltip("%s", title.c_str());
                if (sel) {
                    const ImVec2 csz = fontBody->CalcTextSizeA(h1, FLT_MAX, 0, ICON_CHECK);
                    dl->AddText(fontBody, h1, ImVec2(p1.x - 14 * s - csz.x, p0.y + (rowH - csz.y) * 0.5f), Col(T.accent), ICON_CHECK);
                }
                ImGui::PopID();
            }
            if (g.windows.empty()) ImGui::TextDisabled("%s", tr("No hay ventanas para capturar.", "No windows to capture."));
            ImGui::EndChild();
            ImGui::PopStyleVar(3);
            ImGui::PopStyleColor(2);
            if (!g.s.windowExe.empty() && !FindCaptureWindow(g.s.windowExe, g.s.windowTitle))
                ImGui::TextColored(T.warning, ICON_WARNING "  %s %s", U(g.s.windowTitle.empty() ? g.s.windowExe : g.s.windowTitle).c_str(),
                                   tr("no está abierta.", "is not open."));
            // Game capture: OpenREC's hook copies each frame inside the game (D3D11 / D3D12), so the game
            // keeps Independent Flip and G-Sync / FreeSync while recording (WGC makes DWM compose it).
            ImGui::Dummy(ImVec2(0, 4 * s));
            BeginRow(ICON_BOLT, tr("Captura de juego", "Game capture"),
                     tr("Copia cada fotograma dentro del juego (Direct3D 9 a 12, Vulkan, OpenGL). El juego sigue en Independent "
                        "Flip y G-Sync / FreeSync siguen activos al grabar, y el vídeo tiene un fotograma por cada uno del juego. Si "
                        "no se puede (anti-cheat, generación de fotogramas como XeSS-FG / DLSS-G / FSR FG...) se graba la ventana como siempre.",
                        "Copies each frame inside the game (Direct3D 9 to 12, Vulkan, OpenGL). The game stays in Independent Flip and "
                        "G-Sync / FreeSync stay active while recording, and the video gets one frame per game frame. When it cannot "
                        "(anti-cheat, frame generation such as XeSS-FG / DLSS-G / FSR FG...) the window is recorded as usual."),
                     44 * s);
            Toggle("##gamecap", &g.s.gameCapture);
            EndRow();
            if (g.s.gameCapture) {
                ImGui::PushTextWrapPos(0);
                ImGui::TextColored(T.warning, ICON_WARNING "  %s",
                                   tr("Carga una DLL de OpenREC dentro del juego. Los anti-cheat (Easy Anti-Cheat, BattlEye, Vanguard, "
                                      "FACEIT...) pueden bloquearlo o sancionar la cuenta: OpenREC no la carga si detecta uno, pero no "
                                      "lo uses en juegos online con anti-cheat.",
                                      "Loads an OpenREC DLL into the game. Anti-cheat software (Easy Anti-Cheat, BattlEye, Vanguard, "
                                      "FACEIT...) may block it or ban the account: OpenREC does not load it when it detects one, but do "
                                      "not use it in online games with anti-cheat."));
                ImGui::TextDisabled("%s", tr("Juegos Vulkan: ábrelos con OpenREC ya abierto (uno abierto antes se graba como ventana "
                                             "hasta que lo reabras).",
                                             "Vulkan games: start them with OpenREC already open (one started before is recorded as a "
                                             "window until you restart it)."));
                ImGui::PopTextWrapPos();
                AdminRestartRow(tr("Juegos que se ejecutan como administrador", "Games running as administrator"),
                                tr("Windows pide permiso (UAC) cada vez que empiezas a grabar uno. Con OpenREC como administrador "
                                   "no hay avisos.",
                                   "Windows asks for permission (UAC) every time you start recording one. With OpenREC running as "
                                   "administrator there are no prompts."),
                                s);
                RowSeparator();
                BeginRow(nullptr, tr("Juegos con generación de fotogramas", "Games with frame generation"),
                         tr("Juegos que usan XeSS-FG, DLSS-G o FSR frame generation: apagado se graban como ventana (incluye los "
                            "fotogramas generados); encendido se usa la captura de juego también con ellos.",
                            "Games running XeSS-FG, DLSS-G or FSR frame generation: off, they are recorded as a window (generated "
                            "frames included); on, game capture is used with them too."),
                         44 * s);
                Toggle("##gamecapfg", &g.s.gameCaptureFrameGen);
                EndRow();
                if (g.s.gameCaptureFrameGen) {
                    ImGui::PushTextWrapPos(0);
                    ImGui::TextColored(T.warning, ICON_WARNING "  %s",
                                       tr("Riesgoso: la generación de fotogramas dibuja en los búferes del juego por su cuenta, y "
                                          "copiarlos desde dentro del juego puede provocar un fallo de la GPU (la imagen se congela "
                                          "unos segundos, la grabación se corta, el juego puede cerrarse y algunas interfaces de audio "
                                          "dejan de sonar hasta reiniciarlas).",
                                          "Risky: frame generation draws into the game's buffers on its own, and copying them from "
                                          "inside the game can cause a GPU fault (the picture freezes for a few seconds, the "
                                          "recording stops, the game may close and some audio interfaces go silent until restarted)."));
                    ImGui::PopTextWrapPos();
                }
            }
        }
        EndCard();
    }
    ImGui::EndDisabled();

    // Picture: frame rate, aspect and resolution right here (the rest of the video settings on the Video page).
    if (video) {
        Section(stepTitle("Imagen", "Picture").c_str());
        if (MoreLink("topicture", tr("Vídeo", "Video"))) g.page = Page::Video;
        ImGui::BeginDisabled(recording);
        BeginCard("rpicture");
        PictureRows(s, false);
        EndCard();
        Section(tr("Color y HDR", "Colour and HDR"));
        BeginCard("rcolor");
        const uint32_t cdi = ActiveDisplayIndex();
        ColorRows(cdi < g.displays.size() ? &g.displays[cdi] : nullptr);
        EndCard();
        ImGui::EndDisabled();
    }

    // 2 · Audio: the sources at a glance plus the two choices that change the file.
    if (withAudio) {
    Section(stepTitle("Audio", "Audio").c_str());
    if (MoreLink("toaudio", tr("Mezclador", "Mixer"))) g.page = Page::Audio;
    BeginCard("raudio");
    {
        std::string list;
        for (const auto& a : g.s.audioSources) {
            if (!list.empty()) list += "  ·  ";
            list += SourceLabel(a);
            if (a.muted) list += tr(" (silenciada)", " (muted)");
        }
        if (list.empty()) list = tr("Ninguna: el vídeo no tendrá sonido.", "None: the video will have no sound.");
        BeginRow(ICON_MIXER, tr("Fuentes", "Sources"), list.c_str(), 160 * s);
        if (ImGui::Button((std::string(ICON_EDIT "  ") + tr("Editar", "Edit")).c_str(), ImVec2(-FLT_MIN, 0))) g.page = Page::Audio;
        EndRow();
    }
    ImGui::BeginDisabled(recording);
    RowSeparator();
    ChannelsRow(s);
    if (video) {
        RowSeparator();
        TracksRow(s);
    }
    ImGui::EndDisabled();
    EndCard();
    }

    // 3 · What appears in the video (all of it can change while recording).
    if (video) {
        Section(stepTitle("En el vídeo", "In the video").c_str());
        BeginCard("rinvideo");
        BeginRow(ICON_MOUSE, tr("Puntero del ratón", "Mouse pointer"), CursorModeText(g.s.cursor), 440 * s);
        CursorModeControl(440 * s);
        EndRow();
        if (g.s.cursor == CursorMode::Highlight || g.s.cursor == CursorMode::ClicksOnly) {
            RowSeparator();
            ClickEffectRow(s, true);
        }
        RowSeparator();
        BeginRow(ICON_CHART, tr("Overlay de métricas", "Metrics overlay"),
                 tr("FPS, CPU y GPU dibujados dentro de la grabación.", "FPS, CPU and GPU drawn into the recording."), 160 * s);
        Toggle("##rovv", &g.s.overlayVideo);
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Ajustar…", "Adjust…"))) g.page = Page::Overlay;
        EndRow();
        RowSeparator();
        BeginRow(ICON_KEYBOARD, tr("Teclas y ratón", "Keys and mouse"),
                 tr("Las teclas y clics que pulsas, dibujados dentro de la grabación.", "The keys and clicks you press, drawn into the recording."),
                 160 * s);
        Toggle("##rinv", &g.s.input.video);
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Ajustar…##in", "Adjust…##in"))) g.page = Page::Input;
        EndRow();
        EndCard();
    }

    // Before and during the recording.
    Section(stepTitle("Al grabar", "When recording").c_str());
    BeginCard("rwhen");
    BeginRow(ICON_TIMER, tr("Cuenta regresiva", "Countdown"),
             g.s.countdown ? tr("Números grandes sobre la pantalla o ventana elegida antes de empezar; no salen en el vídeo.",
                                "Big numbers over the chosen display or window before it starts; they are not in the video.")
                           : tr("Empieza a grabar en cuanto lo pides.", "Recording starts as soon as you ask."),
             300 * s);
    ValueChips("##countdown", g.s.countdown, {{0, tr("No", "Off")}, {3, "3 s"}, {5, "5 s"}, {10, "10 s"}}, 300 * s, 0);
    EndRow();
    RowSeparator();
    BeginRow(ICON_HIDE, tr("Ocultar OpenREC en las capturas", "Hide OpenREC from captures"),
             tr("La ventana de OpenREC sigue visible para ti, pero no aparece en la grabación (ni en capturas de otras apps).",
                "OpenREC's window stays visible to you but never appears in the recording (nor in other apps' captures)."),
             44 * s);
    Toggle("##hidecap", &g.s.hideFromCapture);
    EndRow();
    RowSeparator();
    ControlBarRows();
    EndCard();

    // Last step: where the file goes and in which format.
    Section(stepTitle("Guardar", "Save").c_str());
    BeginCard("rsave");
    OutputFolderRow(s);
    RowSeparator();
    ImGui::BeginDisabled(recording);
    if (video) {
        ContainerRow(s);
        if (withAudio) {
            RowSeparator();
            AudioCodecRow(s);
        }
    } else {
        AudioFileRow(s);
    }
    if (withAudio && (video ? g.s.audioCodec == AudioCodec::AC3 : g.s.audioFile == AudioFileFormat::AC3)) {
        RowSeparator();
        Ac3BitrateRow("##rac3r", g.s.ac3BitrateKbps, false, s);
    }
    ImGui::EndDisabled();
    EndCard();

    if (video) {
        Section(tr("Calidad de vídeo", "Video quality"));
        if (MoreLink("tovideo", tr("Vídeo", "Video"))) g.page = Page::Video;
        BeginCard("summary");
        std::string rc = g.s.rateControl == RateControl::Quality ? std::string(tr("calidad ", "quality ")) + std::to_string(g.s.qualityLevel)
                         : (g.s.rateControl == RateControl::CBR ? "CBR " : "VBR ") + std::to_string(g.s.bitrateKbps / 1000) + " Mbps";
        const std::string line = std::string(CodecName(g.s.codec)) + "  ·  " + RateText(g.s.RecordingFps()) + " fps  ·  " +
                                 (g.s.outputHeight ? std::to_string(g.s.outputHeight) + "p" : std::string(tr("resolución nativa", "native resolution"))) +
                                 "  ·  " + rc + (g.s.hdr ? "  ·  HDR10" : g.s.tenBit ? "  ·  10-bit" : "") + "  ·  " +
                                 (withAudio ? tr("audio ", "audio ") + U(AudioCodecName(g.s.audioCodec)) : std::string(tr("sin audio", "no audio")));
        BeginRow(ICON_VIDEO, tr("Códec, imagen y tasa", "Codec, picture and bitrate"), line.c_str(), 160 * s);
        if (ImGui::Button((std::string(ICON_EDIT "  ") + tr("Cambiar", "Change")).c_str(), ImVec2(-FLT_MIN, 0))) g.page = Page::Video;
        EndRow();
        EndCard();
    }
}

// Frame rate (with the display's even divisors), aspect ratio and resolution: on the Video page and,
// for a quick change before recording, on the Record page.
// 10-bit and HDR10 (Video page, and the Record page for a quick change before recording).
void ColorRows(const DisplayInfo* disp) {
    const float s = S();
    const bool h264 = g.s.codec == VideoCodec::H264;
    ImGui::BeginDisabled(h264);
    BeginRow(nullptr, tr("10 bits", "10-bit"), tr("Menos bandas en degradados (HEVC Main10 / AV1 10-bit).", "Less banding in gradients (HEVC Main10 / AV1 10-bit)."),
             44 * s);
    Toggle("##10", &g.s.tenBit);
    EndRow();
    RowSeparator();
    std::string hdrDesc = tr("PQ / BT.2020 cuando Windows HDR está activo en el monitor (Win+Alt+B).",
                             "PQ / BT.2020 when Windows HDR is on for the monitor (Win+Alt+B).");
    if (disp)
        hdrDesc += disp->hdr ? tr("  Este monitor: HDR activo.", "  This monitor: HDR on.")
                   : disp->hdrCapable ? tr("  Este monitor: compatible, HDR apagado.", "  This monitor: capable, HDR off.")
                                      : tr("  Este monitor: SDR.", "  This monitor: SDR.");
    BeginRow(nullptr, "HDR10", hdrDesc.c_str(), 44 * s);
    Toggle("##hdr", &g.s.hdr);
    EndRow();
    ImGui::EndDisabled();
    if (h264)
        ImGui::TextDisabled("%s", tr("H.264 solo admite 8 bits SDR. Elige HEVC o AV1 para 10 bits / HDR.",
                                     "H.264 only supports 8-bit SDR. Pick HEVC or AV1 for 10-bit / HDR."));
}

void PictureRows(float s, bool vsyncRow) {
    const uint32_t di = ActiveDisplayIndex();
    const DisplayInfo* disp = di < g.displays.size() ? &g.displays[di] : nullptr;
    BeginRow(nullptr, tr("Fotogramas por segundo", "Frames per second"),
             tr("Cualquier valor de 1 a 500. Grabar por encima de la frecuencia del monitor repite fotogramas. Por encima de "
                "240 fps la GPU tiene poco margen: mira los fotogramas descartados al terminar.",
                "Any value from 1 to 500. Recording above the monitor refresh rate repeats frames. Above 240 fps the GPU has "
                "little headroom: check the dropped frames when you finish."),
             400 * s);
    {
        SliderF("##fps", g.s.fps, 1, kMaxFps, "%g fps", 250 * s, Settings{}.fps);
        if (g.s.compare != CompareLayout::Off) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::PushFont(fontSmall);
            ImGui::TextColored(T.warning, tr("Comparación activada: el vídeo va a %s fps (Vídeo > Comparar tasas de fotogramas).",
                                             "Comparison on: the video runs at %s fps (Video > Compare frame rates)."),
                               RateText(g.s.RecordingFps()).c_str());
            ImGui::PopFont();
            ImGui::PopTextWrapPos();
        }
        // Rates that divide the display's refresh rate evenly: every recorded frame is the same
        // number of refreshes apart, so motion stays as smooth as on screen.
        const uint32_t hz = disp ? disp->refreshHz : 0;
        auto label = [&](const char* text) {
            ImGui::PushFont(fontSmall);
            ImGui::TextColored(T.textDim, "%s", text);
            ImGui::PopFont();
        };
        if (hz) {
            std::vector<std::pair<double, std::string>> even;
            std::vector<std::string> evenTips;
            char tip[160];
            for (uint32_t n = 1; n <= 12 && even.size() < 6; ++n)
                if (hz % n == 0 && hz / n >= 24 && hz / n <= kMaxFps) {
                    even.push_back({static_cast<double>(hz / n), std::to_string(hz / n)});
                    snprintf(tip, sizeof(tip), tr("1 de cada %u refrescos: movimiento sin tirones", "Every %u%s refresh: no judder"), n,
                             n == 1 ? "st" : n == 2 ? "nd" : n == 3 ? "rd" : "th");
                    evenTips.push_back(n == 1 ? tr("Cada refresco del monitor", "Every refresh of the display") : tip);
                }
            if (!even.empty()) {
                char head[96];
                snprintf(head, sizeof(head), tr("Divisores de tu monitor (%u Hz)", "Divisors of your display (%u Hz)"), hz);
                label(head);
                double pick = g.s.fps;
                if (ValueChips("##evenfps", pick, even, 400 * s, 0, nullptr, &evenTips)) g.s.fps = pick;
            }
        }
        // Common gaming and competitive rates (monitors of 120 to 480 Hz; 540-1000 Hz panels exist, but
        // no encoder keeps up with recording that many frames). Above the display's refresh rate
        // they repeat frames: shown faint.
        {
            // The rates of the monitors' lists, the NTSC ones (29.97, 59.94) included: fractional values are exact.
            static const double kCommon[] = {29.97, 30, 50, 56.25, 59.94, 59.95, 60, 70.07, 72.19, 75.03, 99.97, 120, 143.91, 144,
                                             150, 165, 170, 180, 240, 360, 480};
            std::vector<std::pair<double, std::string>> items;
            std::vector<bool> dim;
            std::vector<std::string> tips;
            for (double f : kCommon) {
                if (f > kMaxFps) continue;
                items.push_back({f, RateText(f)});
                const bool over = hz && f > hz;
                const double ratio = hz ? hz / f : 0;   // whole refreshes per frame: judder-free when it is a whole number
                const bool uneven = hz && f <= hz && std::fabs(ratio - std::round(ratio)) > 0.01;
                dim.push_back(over);
                tips.push_back(over ? tr("Más que la frecuencia del monitor: repite fotogramas", "Above the display's refresh rate: repeats frames")
                               : uneven ? tr("No divide la frecuencia del monitor: leve tironeo", "Does not divide the display's refresh rate: slight judder")
                                        : std::string());
            }
            label(tr("Habituales en juegos", "Common in games"));
            double pick = g.s.fps;
            if (ValueChips("##commonfps", pick, items, 400 * s, 0, &dim, &tips)) g.s.fps = pick;
        }
        if (hz) {
            const double ratio = hz / g.s.fps;
            if (g.s.fps < hz && std::fabs(ratio - std::round(ratio)) > 0.01) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::PushFont(fontSmall);
                ImGui::TextColored(T.warning, tr("%u Hz no es múltiplo de %s fps: el vídeo tendrá un leve tironeo. Los valores de arriba lo evitan.",
                                                 "%u Hz is not a multiple of %s fps: the video will judder slightly. The values above avoid it."),
                                   hz, RateText(g.s.fps).c_str());
                ImGui::PopFont();
                ImGui::PopTextWrapPos();
            }
        }
    }
    EndRow();
    RowSeparator();
    BeginRow(ICON_BOLT, tr("Tasa de fotogramas variable (VRR)", "Variable frame rate (VRR)"),
             g.s.compare != CompareLayout::Off
                 ? tr("Comparación activada: cada salida sigue tomando imágenes a su propia tasa, y el vídeo (o cada archivo) las "
                      "guarda en el instante en que el juego las mostró, sin repetir ninguna. La salida más rápida muestra el ritmo "
                      "real del juego. MP4 y MPEG-PS.",
                      "Comparison on: each output still takes images at its own rate, and the video (or each file) keeps them at "
                      "the moment the game showed them, without repeating any. The fastest output shows the game's real pace. "
                      "MP4 and MPEG-PS.")
                 : tr("Cada fotograma nuevo se guarda con el instante en que se mostró, sin repetir ni saltar fotogramas para "
                      "encajar en una tasa fija: el archivo conserva el ritmo real del juego, sin tironeo cuando sus fps varían. "
                      "Los fps de arriba pasan a ser el máximo. Se ve fluido en un monitor con VRR y un reproductor que respete los "
                      "tiempos (mpv); los navegadores y webs como YouTube lo pasan a tasa fija. MP4 y MPEG-PS.",
                      "Each new frame is saved with the moment it was shown, without repeating or skipping frames to fit a fixed "
                      "rate: the file keeps the game's real pace, without judder when its fps vary. The fps above become the "
                      "maximum. It plays smoothly on a VRR display with a player that honours the timing (mpv); browsers and sites "
                      "like YouTube turn it into a fixed rate. MP4 and MPEG-PS."),
             44 * s);
    if (Toggle("##vfr", &g.s.variableFps)) g.s.Save();
    EndRow();
    if (vsyncRow) {
        RowSeparator();
        BeginRow(ICON_MONITOR, tr("Sincronizar con el monitor", "Sync with the display"),
                 tr("Toma cada fotograma a mitad de un refresco del monitor, nunca justo en el cambio: sin tirones ni fotogramas "
                    "repetidos que en pantalla no estaban. No se aplica con Desktop Duplication. Con G-Sync / FreeSync en marcha (refresco variable) usa el reloj normal.",
                    "Takes each frame in the middle of a display refresh, never right at the change: no judder or repeated frames "
                    "that were not on screen. Not used with Desktop Duplication. While G-Sync / FreeSync varies the refresh rate it uses the normal clock."),
                 44 * s);
        Toggle("##vsync", &g.s.vsyncCapture);
        EndRow();
        // Display capture method: Windows.Graphics.Capture where Windows supports it borderless and
        // uncapped (11 24H2+), Desktop Duplication otherwise or when chosen here.
        static const bool wgcDisplay = DisplayWgcSupported();
        RowSeparator();
        BeginRow(ICON_MONITOR, tr("Pantalla completa con Desktop Duplication", "Full display with Desktop Duplication"),
                 wgcDisplay
                     ? tr("Por defecto se usa Windows Graphics Capture: más fluido y sincronizado con el monitor, pero mientras graba "
                          "Windows compone la pantalla y un juego a pantalla completa pierde Independent Flip y el VRR (G-Sync / FreeSync). "
                          "Desktop Duplication los mantiene. Para un juego concreto es mejor «Ventana» con «Captura de juego».",
                          "By default Windows Graphics Capture is used: smoother and in sync with the display, but while it records Windows "
                          "composes the screen and a full-screen game loses Independent Flip and VRR (G-Sync / FreeSync). Desktop "
                          "Duplication keeps them. For one game, «Window» with «Game capture» is better.")
                     : tr("Esta versión de Windows graba la pantalla completa siempre con Desktop Duplication (Windows Graphics Capture "
                          "sin borde amarillo ni límite de 60 fps necesita Windows 11 24H2).",
                          "This Windows version always records a full display with Desktop Duplication (Windows Graphics Capture with no "
                          "yellow border or 60 fps cap needs Windows 11 24H2)."),
                 44 * s);
        ImGui::BeginDisabled(!wgcDisplay);
        bool dda = g.s.duplicationCapture || !wgcDisplay;
        if (Toggle("##dda", &dda)) g.s.duplicationCapture = dda;
        ImGui::EndDisabled();
        EndRow();
    }
    RowSeparator();
    const uint32_t nativeH = g.s.captureMode == CaptureMode::Display && disp ? disp->height : 0;
    const bool upscaled = nativeH && g.s.outputHeight > nativeH;
    const double nativeAr = nativeH ? static_cast<double>(disp->width) / nativeH : 0;   // 0: unknown (window)
    const double ar = AspectRatio(g.s.aspect, nativeAr);
    // "3840×2160" for a height with the chosen aspect (just "2160p" when the window's ratio is unknown)
    auto dims = [&](uint32_t h) {
        if (ar <= 0) return std::to_string(h) + "p";
        const uint32_t w = static_cast<uint32_t>(std::lround(h * ar)) & ~1u;
        return std::to_string(w) + "×" + std::to_string(h);
    };

    // Aspect ratio first: it decides the width of every resolution below.
    BeginRow(nullptr, tr("Relación de aspecto", "Aspect ratio"),
             g.s.aspect == AspectMode::Native ? tr("La de la pantalla o ventana, sin barras.", "That of the display or window, no bars.")
                                              : tr("Distinta de la nativa: se añaden barras, la imagen nunca se deforma.",
                                                   "Other than native: bars are added, the picture is never stretched."),
             430 * s);
    {
        struct Chip { AspectMode m; const char* label; const char* tip; };
        const Chip chips[] = {
            {AspectMode::Native, tr("Nativa", "Native"), tr("La de la fuente", "The source's own")},
            {AspectMode::Ratio16x9, "16:9", tr("Panorámica estándar (YouTube, TV)", "Standard widescreen (YouTube, TV)")},
            {AspectMode::Ratio16x10, "16:10", tr("Portátiles y monitores 16:10", "Laptops and 16:10 monitors")},
            {AspectMode::Ratio21x9, "21:9", tr("Ultrapanorámica", "Ultrawide")},
            {AspectMode::Ratio32x9, "32:9", tr("Superultrapanorámica", "Super ultrawide")},
            {AspectMode::Ratio4x3, "4:3", tr("Clásica", "Classic")},
            {AspectMode::Ratio3x2, "3:2", tr("Surface, fotografía", "Surface, photography")},
            {AspectMode::Ratio1x1, "1:1", tr("Cuadrada (Instagram)", "Square (Instagram)")},
            {AspectMode::Ratio4x5, "4:5", tr("Vertical de feed (Instagram)", "Portrait feed (Instagram)")},
            {AspectMode::Ratio9x16, "9:16", tr("Vertical (Shorts, TikTok, Reels)", "Portrait (Shorts, TikTok, Reels)")},
        };
        // 5 per line, fewer when the labels would not fit
        const float rowW = std::min(430 * s, ImGui::GetContentRegionAvail().x), sp = ImGui::GetStyle().ItemSpacing.x;
        float widest = 0;
        for (const auto& c : chips) widest = std::max(widest, ImGui::CalcTextSize(c.label).x);
        int perLine = 5;
        while (perLine > 1 && (rowW - (perLine - 1) * sp) / perLine < widest + ImGui::GetStyle().FramePadding.x * 2) --perLine;
        const float chipW = (rowW - (perLine - 1) * sp) / perLine;
        for (int i = 0; i < static_cast<int>(std::size(chips)); ++i) {
            if (i % perLine) ImGui::SameLine();
            const bool sel = g.s.aspect == chips[i].m;
            if (sel) {
                ImGui::PushStyleColor(ImGuiCol_Button, T.accent);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, T.accentHover);
                ImGui::PushStyleColor(ImGuiCol_Text, T.accentText);
            }
            ImGui::PushID(i);
            if (ImGui::Button(chips[i].label, ImVec2(chipW, 0))) g.s.aspect = chips[i].m;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", chips[i].tip);
            ImGui::PopID();
            if (sel) ImGui::PopStyleColor(3);
        }
    }
    EndRow();
    RowSeparator();

    BeginRow(nullptr, tr("Resolución", "Resolution"),
             upscaled ? tr("Por encima de la pantalla: la GPU escala la imagen hacia arriba (útil para plataformas que dan más calidad a 1440p / 4K).",
                           "Above the display: the GPU scales the picture up (useful for platforms that give 1440p / 4K more quality).")
                      : tr("Nativa = píxel a píxel. Se puede bajar o subir; H.264 llega a 4096 por lado, HEVC y AV1 a 8192.",
                           "Native = pixel for pixel. It can go lower or higher; H.264 goes up to 4096 per side, HEVC and AV1 to 8192."),
             260 * s);
    {
        std::vector<std::string> names{nativeH ? std::string(tr("Nativa: ", "Native: ")) + dims(nativeH)
                                               : std::string(tr("Nativa (alto de la ventana)", "Native (window height)"))};
        std::vector<uint32_t> values{0};
        static const uint32_t steps[] = {4320u, 2880u, 2160u, 1800u, 1440u, 1200u, 1080u, 900u, 720u, 540u, 480u, 360u};
        for (uint32_t h : steps) {
            if (h == nativeH) continue;   // that is "Native"
            const char* tag = h == 4320 ? "  8K" : h == 2880 ? "  5K" : h == 2160 ? "  4K" : h == 1440 ? "  QHD" : h == 1080 ? "  Full HD" : h == 720 ? "  HD" : "";
            std::string label = dims(h);
            if (ar > 0) label += "  ·  " + std::to_string(h) + "p";
            names.push_back(label + tag + (nativeH && h > nativeH ? tr("  · escalado ↑", "  · upscaled ↑") : ""));
            values.push_back(h);
        }
        names.push_back(tr("Personalizada…", "Custom…"));
        values.push_back(UINT32_MAX);
        static bool custom = false;
        int idx = -1;
        for (size_t i = 0; i < values.size(); ++i)
            if (values[i] == g.s.outputHeight) idx = static_cast<int>(i);
        if (idx < 0 || custom) idx = static_cast<int>(values.size()) - 1;   // a height not in the list
        if (ComboStrings("##res", idx, names, 260 * s)) {
            custom = values[idx] == UINT32_MAX;
            if (!custom) g.s.outputHeight = values[idx];
            else if (!g.s.outputHeight) g.s.outputHeight = nativeH ? nativeH : 1080;
        }
        if (idx == static_cast<int>(values.size()) - 1) {
            ImGui::SetNextItemWidth(260 * s);
            int h = static_cast<int>(g.s.outputHeight);
            if (ValueField("##resh", h, 120, 8192, 260 * s, "%d", 2, 120)) g.s.outputHeight = static_cast<uint32_t>(h) & ~1u;
            ImGui::TextDisabled("%s  →  %s", tr("Alto en píxeles (120–8192)", "Height in pixels (120–8192)"),
                                dims(g.s.outputHeight ? g.s.outputHeight : 1080).c_str());
        }
    }
    EndRow();
}

// ------------------------------------------------------------------ Video page

void PageVideo() {
    const float s = S();
    const bool recording = g.rec.IsRecording();
    if (g.s.recordKind == RecordKind::AudioOnly) {
        BeginCard("ao");
        ImGui::TextColored(T.warning, ICON_INFO "  %s", tr("Está elegido \"Solo audio\" en la página Grabar: estos ajustes se usan al grabar vídeo.",
                                                            "\"Audio only\" is selected on the Record page: these settings apply when recording video."));
        ImGui::BeginDisabled(recording);
        if (ImGui::Button((std::string(ICON_VIDEO "  ") + tr("Grabar vídeo", "Record video")).c_str())) g.s.recordKind = RecordKind::Video;
        ImGui::EndDisabled();
        EndCard();
    }
    ImGui::BeginDisabled(recording);
    const uint32_t di = ActiveDisplayIndex();
    const DisplayInfo* disp = di < g.displays.size() ? &g.displays[di] : nullptr;
    const uint64_t displayLuid = disp ? disp->adapterLuid : 0;

    Section(tr("Códec y codificador", "Codec and encoder"));
    BeginCard("codec");
    BeginRow(ICON_VIDEO, tr("Códec", "Codec"),
             tr("HEVC y AV1 permiten 10 bits y HDR10. AV1 necesita RTX 40 / RX 7000 / Arc o posterior.",
                "HEVC and AV1 allow 10-bit and HDR10. AV1 needs RTX 40 / RX 7000 / Arc or later."),
             330 * s);
    int codec = static_cast<int>(g.s.codec);
    static const char* codecs[] = {"H.264", "HEVC", "AV1"};
    if (Segmented("codec", &codec, codecs, 3, 330 * s)) {
        g.s.codec = static_cast<VideoCodec>(codec);
        g.s.encoderKey.clear();
        g.s.encoderMode = EncoderMode::Auto;
    }
    EndRow();
    RowSeparator();
    const auto encs = g.hw.ForCodec(g.s.codec, true);
    BeginRow(ICON_CHIP, tr("Codificador", "Encoder"),
             tr("Por hardware: NVENC (NVIDIA), AMF (AMD), Quick Sync (Intel). Automático elige la GPU del monitor.",
                "Hardware: NVENC (NVIDIA), AMF (AMD), Quick Sync (Intel). Automatic picks the GPU of the monitor."),
             420 * s);
    {
        std::vector<std::string> names{tr("Automático", "Automatic")};
        int sel = 0;
        for (size_t i = 0; i < encs.size(); ++i) {
            names.push_back(EncoderLabel(*encs[i], displayLuid));
            if (encs[i]->Key() == g.s.encoderKey) sel = static_cast<int>(i) + 1;
        }
        if (ComboStrings("##enc", sel, names, 420 * s)) {
            if (sel == 0 || !encs[sel - 1]->usable) { g.s.encoderKey.clear(); g.s.encoderMode = EncoderMode::Auto; }
            else {
                g.s.encoderKey = encs[sel - 1]->Key();
                g.s.encoderMode = encs[sel - 1]->hardware ? EncoderMode::Hardware : EncoderMode::Software;
            }
        }
    }
    EndRow();
    bool anyUsable = false;
    for (auto* e : encs) anyUsable |= e->usable;
    if (!anyUsable)
        ImGui::TextColored(T.warning, ICON_WARNING "  %s", tr("Ningún codificador funciona para este códec en este equipo.",
                                                               "No encoder works for this codec on this computer."));
    RowSeparator();
    BeginRow(nullptr, tr("Control de tasa", "Rate control"),
             tr("CBR: tasa fija (streaming). VBR: tasa media con picos. Calidad constante: tamaño variable.",
                "CBR: fixed rate (streaming). VBR: average rate with peaks. Constant quality: variable size."),
             260 * s);
    ComboEnum("##rc", g.s.rateControl,
              {tr("CBR (tasa constante)", "CBR (constant bitrate)"), tr("VBR (tasa variable)", "VBR (variable bitrate)"),
               tr("Calidad constante", "Constant quality")},
              260 * s);
    EndRow();
    RowSeparator();
    if (g.s.rateControl == RateControl::Quality) {
        BeginRow(nullptr, tr("Calidad", "Quality"), tr("1 = archivo pequeño, 100 = casi sin pérdidas.", "1 = small file, 100 = nearly lossless."), 260 * s);
        SliderU("##q", g.s.qualityLevel, 1, 100, "%d", 260 * s, Settings{}.qualityLevel);
        EndRow();
    } else {
        BeginRow(nullptr, tr("Tasa de bits", "Bitrate"),
                 tr("Mbit/s. Referencia: 1440p60 ≈ 30-50, 4K120 ≈ 100-150.", "Mbit/s. Guide: 1440p60 ≈ 30-50, 4K120 ≈ 100-150."), 260 * s);
        int mbps = static_cast<int>(g.s.bitrateKbps / 1000);
        if (SliderI("##mbps", mbps, 1, 2000, "%d Mbps", 260 * s, static_cast<int>(Settings{}.bitrateKbps / 1000), ImGuiSliderFlags_Logarithmic))
            g.s.bitrateKbps = static_cast<uint32_t>(mbps) * 1000;
        EndRow();
    }
    RowSeparator();
    ContainerRow(s);
    EndCard();

    Section(tr("Imagen", "Picture"));
    BeginCard("image");
    PictureRows(s, true);
    EndCard();

    // Frame rate comparison: one capture, 2-4 outputs at their own rates.
    Section(tr("Comparar tasas de fotogramas", "Compare frame rates"));
    BeginCard("compare");
    BeginRow(ICON_CHART, tr("Comparación", "Comparison"),
             tr("Graba la misma imagen como varias salidas, cada una con su propia tasa. Cuadrícula: 2 a 4 salidas a tamaño "
                "completo en un solo vídeo más grande (2 lado a lado, 3 o 4 en dos filas). Partida: A / B en una sola salida, "
                "la mitad izquierda a una tasa y la derecha a otra. Archivos: 2 a 4 vídeos completos, uno por salida.",
                "Records the same image as several outputs, each at its own rate. Grid: 2 to 4 full-size outputs in one bigger "
                "video (2 side by side, 3 or 4 in two rows). Split: A / B in one output, the left half at one rate and the "
                "right half at another. Files: 2 to 4 full videos, one per output."),
             440 * s);
    SegmentedEnum("##cmp", g.s.compare, {tr("Desactivada", "Off"), tr("Cuadrícula", "Grid"), tr("Partida", "Split"), tr("Archivos", "Files")},
                  440 * s);
    EndRow();
    if (g.s.compare != CompareLayout::Off) {
        const bool split = g.s.compare == CompareLayout::Split;
        const uint32_t count = split ? 2 : g.s.compareCount;
        if (!split) {
            RowSeparator();
            BeginRow(nullptr, tr("Salidas", "Outputs"), tr("Cuántas tasas se comparan.", "How many rates are compared."), 200 * s);
            int n = static_cast<int>(g.s.compareCount) - 2;
            static const char* counts[] = {"2", "3", "4"};
            if (Segmented("cmpn", &n, counts, 3, 200 * s)) g.s.compareCount = static_cast<uint32_t>(n + 2);
            EndRow();
        }
        const double videoFps = g.s.RecordingFps();
        const uint32_t hz = disp ? disp->refreshHz : 0;
        static const double kDefaults[kMaxCompare] = {60, 30, 120, 24};
        // whole multiple test for frame rates (29.97 and 59.94 are not exact divisors of anything)
        auto divides = [](double big, double part) { const double r = big / part; return std::fabs(r - std::round(r)) < 0.01; };
        for (uint32_t i = 0; i < count; ++i) {
            RowSeparator();
            char title[48], id[16];
            snprintf(title, sizeof(title), split ? (i == 0 ? "A" : "B") : tr("Salida %u", "Output %u"), i + 1);
            snprintf(id, sizeof(id), "##cmpf%u", i);
            const char* desc = split ? (i == 0 ? tr("Mitad izquierda.", "Left half.") : tr("Mitad derecha.", "Right half."))
                             : g.s.compare == CompareLayout::Files ? tr("Su propio archivo, a tamaño completo.", "Its own file, at full size.")
                             : count == 2 ? (i == 0 ? tr("A la izquierda.", "On the left.") : tr("A la derecha.", "On the right."))
                             : i == 0 ? tr("Arriba a la izquierda.", "Top left.")
                             : i == 1 ? tr("Arriba a la derecha.", "Top right.")
                             : count == 3 ? tr("Abajo, centrada.", "Bottom, centred.") : tr("Abajo a la derecha.", "Bottom right.");
            if (g.s.compare == CompareLayout::Grid && count == 4 && i == 2) desc =tr("Abajo a la izquierda.", "Bottom left.");
            BeginRow(nullptr, title, desc, 330 * s);
            SliderF(id, g.s.compareFps[i], 1, kMaxFps, "%g fps", 330 * s, kDefaults[i]);
            const double f = g.s.compareFps[i];
            if (g.s.compare != CompareLayout::Files && !divides(videoFps, f))
                ControlNote(T.warning, tr("No divide la tasa del vídeo: ritmo irregular.", "Does not divide the video rate: uneven pace."));
            else if (g.s.compare == CompareLayout::Files && !divides(videoFps, f))
                ControlNote(T.warning, tr("No divide la tasa más alta: ritmo irregular.", "Does not divide the highest rate: uneven pace."));
            else if (hz && f > hz)
                ControlNote(T.textDim, tr("Más que el monitor: repite fotogramas.", "Above the display: repeats frames."));
            EndRow();
        }
        RowSeparator();
        BeginRow(ICON_CHART, tr("Métricas de cada salida", "Metrics for each output"),
                 tr("Un panel de métricas en cada salida, con sus propios FPS, tiempos de fotograma y mínimos (el mismo "
                    "ajuste que «Métricas en el vídeo» de la página Overlay, con su diseño y esquina).",
                    "A metrics panel in each output, with its own FPS, frame times and lows (the same setting as «Metrics in "
                    "the video» on the Overlay page, with its layout and corner)."),
                 44 * s);
        Toggle("##cmpov", &g.s.overlayVideo);
        EndRow();
        ImGui::PushFont(fontSmall);
        ImGui::PushTextWrapPos(0);
        if (g.s.compare == CompareLayout::Files) {
            ImGui::TextColored(T.textDim,
                               tr("Cada archivo se graba a su tasa, a la resolución elegida arriba y con el audio; el nombre lleva el "
                                  "número de salida y sus fps. Usa un codificador por archivo (NVENC admite 8 a la vez).",
                                  "Each file is recorded at its rate, at the resolution chosen above and with the audio; its name "
                                  "carries the output number and its fps. One encoder per file (NVENC allows 8 at once)."));
        } else {
            ImGui::TextColored(T.textDim,
                               tr("El vídeo se graba a %u fps, la tasa más alta; las demás salidas repiten su imagen hasta su siguiente "
                                  "fotograma. Para un ritmo regular usa tasas que dividan %u.",
                                  "The video is recorded at %u fps, the highest rate; the other outputs repeat their image until their next "
                                  "frame. For an even pace use rates that divide %u."),
                               videoFps, videoFps);
            if (g.s.compare == CompareLayout::Grid && disp) {
                const uint32_t w = disp->width * 2, h = disp->height * (count > 2 ? 2 : 1);
                ImGui::TextColored(w > 4096 && g.s.codec == VideoCodec::H264 ? T.warning : T.textDim,
                                   tr("Con la pantalla entera, la cuadrícula mide %u × %u (con «Resolución» nativa)%s.",
                                      "With the whole display, the grid is %u × %u (with native «Resolution»)%s."),
                                   w, h,
                                   w > 8192 || h > 8192 ? tr(": demasiado para cualquier códec, baja la resolución",
                                                             ": too large for any codec, lower the resolution")
                                   : w > 4096 && g.s.codec == VideoCodec::H264 ? tr(": H.264 llega a 4096, usa HEVC o AV1",
                                                                                     ": H.264 stops at 4096, use HEVC or AV1")
                                                                               : "");
            }
        }
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
    }
    EndCard();

    Section(tr("Color", "Colour"));
    BeginCard("color");
    ColorRows(disp);
    EndCard();
    ImGui::EndDisabled();
}

// ------------------------------------------------------------------ Audio page

void UpdateMeters(AudioMixer* mixer) {
    const size_t n = g.s.audioSources.size();
    g.sourceMeters.resize(n);
    const float decay = std::pow(0.5f, ImGui::GetIO().DeltaTime / 0.12f);   // half every 120 ms
    auto apply = [&](MeterState& m, const std::array<float, kMaxChannels>& peaks) {
        for (size_t c = 0; c < kMaxChannels; ++c) m.level[c] = std::max(peaks[c], m.level[c] * decay);
    };
    std::array<float, kMaxChannels> zero{};
    for (size_t i = 0; i < n; ++i) apply(g.sourceMeters[i], mixer && i < mixer->SourceCount() ? mixer->TakeSourcePeaks(i) : zero);
    apply(g.masterMeter, mixer ? mixer->TakeMasterPeaks() : zero);
}

void AddSourceMenu() {
    const std::string channels = tr(" canales)", " channels)");
    if (ImGui::BeginMenu((std::string(ICON_VOLUME "  ") + tr("Salida del sistema (lo que suena)", "System output (what plays)")).c_str())) {
        if (ImGui::MenuItem(tr("Salida predeterminada", "Default output"))) g.s.audioSources.push_back({AudioSourceKind::Output, L""});
        ImGui::Separator();
        for (const auto& d : g.renders)
            if (ImGui::MenuItem((U(d.name) + "   (" + std::to_string(d.channels) + channels).c_str()))
                g.s.audioSources.push_back({AudioSourceKind::Output, d.id});
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu((std::string(ICON_MIC "  ") + tr("Entrada (micrófono, línea)", "Input (microphone, line)")).c_str())) {
        if (ImGui::MenuItem(tr("Micrófono predeterminado", "Default microphone"))) g.s.audioSources.push_back({AudioSourceKind::Input, L""});
        ImGui::Separator();
        for (const auto& d : g.captures)
            if (ImGui::MenuItem((U(d.name) + "   (" + std::to_string(d.channels) + channels).c_str()))
                g.s.audioSources.push_back({AudioSourceKind::Input, d.id});
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu((std::string(ICON_APP "  ") + tr("Una aplicación", "An application")).c_str())) {
        if (ImGui::MenuItem(tr("App de la ventana capturada", "App of the captured window"))) g.s.audioSources.push_back({AudioSourceKind::App, L""});
        ImGui::Separator();
        for (const auto& a : g.apps)
            if (ImGui::MenuItem((U(a.exe) + (a.title.empty() ? "" : "   —   " + U(a.title))).c_str()))
                g.s.audioSources.push_back({AudioSourceKind::App, a.exe});
        if (g.apps.empty()) ImGui::TextDisabled("%s", tr("Ninguna app está reproduciendo audio", "No app is playing audio"));
        ImGui::EndMenu();
    }
}

void PageAudio() {
    const float s = S();
    const bool recording = g.rec.IsRecording();
    AudioMixer* live = recording ? g.rec.Mixer() : nullptr;

    if (g.s.recordKind == RecordKind::VideoOnly) {
        BeginCard("vo");
        ImGui::TextColored(T.warning, ICON_INFO "  %s", tr("Está elegido \"Solo vídeo\" en la página Grabar: estas fuentes no se graban.",
                                                            "\"Video only\" is selected on the Record page: these sources are not recorded."));
        ImGui::BeginDisabled(recording);
        if (ImGui::Button((std::string(ICON_VOLUME "  ") + tr("Grabar vídeo con audio", "Record video with audio")).c_str()))
            g.s.recordKind = RecordKind::Video;
        ImGui::EndDisabled();
        EndCard();
    }

    // Idle metering: run our own mixer with the same sources while this page is open.
    if (!recording) {
        const std::wstring sig = MixerSignature();
        if (sig != g.monitorSignature || !g.monitor.Active()) {
            g.monitor.Stop();
            std::vector<std::wstring> errors;
            if (!g.s.audioSources.empty()) {
                g.monitor.Start(g.s.audioSources, g.s.audioChannels, CapturedWindowPid(), errors);
                for (size_t i = 0; i < g.s.audioSources.size(); ++i)
                    g.monitor.SetGain(i, g.s.audioSources[i].gainDb, g.s.audioSources[i].muted);
                g.monitor.StartMonitor();
            }
            g.monitorSignature = sig;
        }
        live = g.monitor.Active() ? &g.monitor : nullptr;
    }
    UpdateMeters(live);

    Section(tr("Formato", "Format"));
    ImGui::BeginDisabled(recording);
    BeginCard("format");
    ChannelsRow(s);
    RowSeparator();
    TracksRow(s);
    RowSeparator();
    AudioCodecRow(s);
    if (g.s.audioCodec == AudioCodec::AAC || g.s.audioFile == AudioFileFormat::M4A_AAC) {
        RowSeparator();
        BeginRow(nullptr, tr("Tasa AAC", "AAC bitrate"),
                 g.s.audioChannels == 8   ? tr("AAC de Windows llega hasta 5.1: para 7.1 usa FLAC o ALAC.", "Windows AAC goes up to 5.1: use FLAC or ALAC for 7.1.")
                 : g.s.audioChannels == 6 && g.s.aacBitrateKbps == 160
                     ? tr("En 5.1 el codificador no tiene 160 kbit/s: se usan 192.", "In 5.1 the encoder has no 160 kbit/s: 192 is used.")
                     : "",
                 300 * s);
        static const uint32_t rates[] = {96, 128, 160, 192, 256, 320};
        std::vector<std::string> names;
        int ri = 3;
        for (int i = 0; i < 6; ++i) {
            names.push_back(std::to_string(rates[i]) + " kbit/s");
            if (g.s.aacBitrateKbps == rates[i]) ri = i;
        }
        if (ComboStrings("##aacr", ri, names, 300 * s)) g.s.aacBitrateKbps = rates[ri];
        EndRow();
    }
    RowSeparator();
    AudioFileRow(s);
    if (g.s.audioCodec == AudioCodec::AC3 || g.s.audioFile == AudioFileFormat::AC3) {
        RowSeparator();
        Ac3BitrateRow("##ac3r", g.s.ac3BitrateKbps, false, s);
    }
    EndCard();
    ImGui::EndDisabled();

    Section(tr("Mezclador", "Mixer"));
    ImGui::BeginDisabled(recording);
    if (ImGui::Button((std::string(ICON_ADD "  ") + tr("Añadir fuente", "Add source")).c_str())) {
        RefreshApps();
        ImGui::OpenPopup("addsrc");
    }
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("addsrc")) {
        AddSourceMenu();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", recording ? tr("Volumen y silencio se pueden cambiar durante la grabación.", "Volume and mute can be changed while recording.")
                                        : tr("Los vúmetros muestran la señal en vivo.", "The meters show the live signal."));
    ImGui::PopTextWrapPos();

    const float stripW = 172 * s, meterH = 170 * s;
    const uint32_t ch = g.s.audioChannels;
    std::vector<const char*> chLabels;
    for (uint32_t c = 0; c < ch; ++c) chLabels.push_back(ChannelName(ch, c));

    ImGui::BeginChild("mixer", ImVec2(-FLT_MIN, meterH + 156 * s), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    int removeIdx = -1;
    for (size_t i = 0; i < g.s.audioSources.size(); ++i) {
        AudioSourceConfig& src = g.s.audioSources[i];
        ImGui::PushID(static_cast<int>(i));
        if (i) ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, T.card);
        ImGui::PushStyleColor(ImGuiCol_Border, T.cardBorder);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * s, 12 * s));
        ImGui::BeginChild("strip", ImVec2(stripW, meterH + 146 * s), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar);
        ImGui::PushFont(fontSmall);
        const std::string kind = KindLabel(src.kind);
        const std::string kindShown = Ellipsize(fontSmall, kind, stripW - 24 * s);
        ImGui::TextDisabled("%s", kindShown.c_str());
        if (kindShown != kind && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kind.c_str());
        ImGui::PopFont();
        const std::string name = SourceLabel(src);
        // One line only: long device names are cut with "…" (full name in the tooltip) so they never run into the meter.
        const std::string shown = Ellipsize(ImGui::GetFont(), name, stripW - 24 * s);
        ImGui::TextUnformatted(shown.c_str());
        if (shown != name && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", name.c_str());
        ImGui::SetCursorPosY(std::max(60 * s, ImGui::GetCursorPosY() + 4 * s));

        const MeterState& m = i < g.sourceMeters.size() ? g.sourceMeters[i] : MeterState{};
        const float meterW = std::min(stripW - 74 * s, ch * 12 * s);
        VuMeter("vu", m.level.data(), static_cast<int>(ch), ImVec2(meterW, meterH), chLabels.data());
        ImGui::SameLine(meterW + 28 * s);
        float gain = src.gainDb;
        const ImVec2 gainSize(28 * s, meterH - fontSmall->FontSize);
        if (DoubleClickIn(gainSize)) {   // double click: back to 0 dB
            ImGui::Dummy(gainSize);
            if (src.gainDb != 0) {
                src.gainDb = 0;
                if (live) live->SetGain(i, src.gainDb, src.muted);
            }
        } else {
            if (ImGui::VSliderFloat("##gain", gainSize, &gain, -60.0f, 12.0f, "")) {
                src.gainDb = std::round(gain);   // whole dB when dragged; the typed field keeps halves
                if (live) live->SetGain(i, src.gainDb, src.muted);
            }
            ResetTip();
        }
        // the gain typed from the keyboard
        if (ValueField("##gaini", src.gainDb, -60.0f, 12.0f, stripW - 24 * s, "%+.1f dB")) {
            src.gainDb = std::round(src.gainDb * 2) / 2;
            if (live) live->SetGain(i, src.gainDb, src.muted);
        }
        const float bw = (stripW - 24 * s - 6 * s) / 2;
        if (src.muted) {
            ImGui::PushStyleColor(ImGuiCol_Button, T.danger);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        }
        if (ImGui::Button(src.muted ? ICON_MUTE "##m" : ICON_VOLUME "##m", ImVec2(bw, 0))) {
            src.muted = !src.muted;
            if (live) live->SetGain(i, src.gainDb, src.muted);
        }
        if (src.muted) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", src.muted ? tr("Activar sonido", "Unmute") : tr("Silenciar", "Mute"));
        ImGui::SameLine(0, 6 * s);
        ImGui::BeginDisabled(recording);
        if (ImGui::Button(ICON_DELETE "##d", ImVec2(bw, 0))) removeIdx = static_cast<int>(i);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Quitar fuente", "Remove source"));
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        ImGui::PopID();
    }
    // master
    if (!g.s.audioSources.empty()) ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(T.accent.x, T.accent.y, T.accent.z, 0.10f));
    ImGui::PushStyleColor(ImGuiCol_Border, T.cardBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * s, 12 * s));
    ImGui::BeginChild("master", ImVec2(std::max(stripW * 0.8f, ch * 14 * s + 30 * s), meterH + 146 * s),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    ImGui::PushFont(fontSmall);
    ImGui::TextDisabled(ICON_MIXER "  %s", tr("Mezcla", "Mix"));
    ImGui::PopFont();
    ImGui::TextUnformatted(tr("Maestro", "Master"));
    ImGui::SetCursorPosY(std::max(60 * s, ImGui::GetCursorPosY() + 4 * s));
    VuMeter("master", g.masterMeter.level.data(), static_cast<int>(ch), ImVec2(ch * 14 * s, meterH), chLabels.data());
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    ImGui::EndChild();

    if (removeIdx >= 0) g.s.audioSources.erase(g.s.audioSources.begin() + removeIdx);
    if (g.s.audioSources.empty())
        ImGui::TextDisabled("%s", tr("Sin fuentes: el vídeo se grabará sin audio.", "No sources: the video will be recorded without audio."));
}

// ------------------------------------------------------------------ Overlay page

std::string F(float v, const char* fmt) {
    if (v < 0) return "—";
    char b[64];
    snprintf(b, sizeof(b), fmt, v);
    return b;
}

void FontFamilyCombo(const char* id, std::wstring& family, float width) {
    static const wchar_t* families[] = {L"Segoe UI Variable Text", L"Segoe UI Variable Display", L"Segoe UI", L"Bahnschrift",
                                        L"Cascadia Mono", L"Consolas", L"Arial", L"Verdana", L"Tahoma", L"Calibri", L"Trebuchet MS"};
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo(id, U(family).c_str())) {
        for (const wchar_t* f : families) {
            const bool sel = family == f;
            if (ImGui::Selectable(U(f).c_str(), sel)) family = f;
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
}

void PageOverlay() {
    const float s = S();
    OverlayConfig& o = g.s.ov;
    g.overlayPageVisible = true;

    Section(tr("Superposición de métricas", "Metrics overlay"));
    BeginCard("ov");
    const std::string screenDesc = std::string(tr("Nunca aparece en la grabación ni en otras capturas. Se ve sobre juegos en ventana o sin bordes; "
                                                  "con pantalla completa exclusiva, al salir con Alt+Tab. Atajo: ",
                                                  "Never shows up in the recording or other captures. It shows over windowed or borderless "
                                                  "games; with exclusive full screen, after Alt+Tab. Shortcut: ")) +
                                   HotkeyText(g.s.hotkeys[kHkOverlay]);
    BeginRow(ICON_MONITOR, tr("Mostrar en pantalla", "Show on screen"), screenDesc.c_str(), 44 * s);
    Toggle("##ovs", &g.s.overlayScreen);
    EndRow();
    RowSeparator();
    BeginRow(ICON_VIDEO, tr("Incluir en el vídeo", "Include in the video"),
             tr("Dibuja el panel dentro de la grabación (se puede cambiar mientras se graba).", "Draws the panel into the recording (can be changed while recording)."),
             44 * s);
    Toggle("##ovv", &g.s.overlayVideo);
    EndRow();
    RowSeparator();
    EditPanelsRow(s);
    RowSeparator();
    PlacementRow("##ovplace", o.place, s);
    EndCard();

    Section(tr("Diseño", "Layout"));
    BeginCard("ovlayout");
    BeginRow(nullptr, tr("Estilo", "Style"),
             tr("Completo: tarjetas con gráfico. Compacto: tabla tipo RTSS. Mínimo: solo FPS y tiempos.",
                "Full: cards with graph. Compact: RTSS-like table. Minimal: FPS and frame times only."),
             330 * s);
    SegmentedEnum("ovl", o.layout, {tr("Completo", "Full"), tr("Compacto", "Compact"), tr("Mínimo", "Minimal")}, 330 * s);
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Escala", "Scale"), tr("Sobre el tamaño automático según la resolución.", "On top of the automatic size for the resolution."), 260 * s);
    SliderU("##ovscale", o.scale, 50, 250, "%d %%", 260 * s, OverlayConfig{}.scale);
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Ancho", "Width"), nullptr, 260 * s);
    SliderU("##ovwidth", o.width, 70, 250, "%d %%", 260 * s, OverlayConfig{}.width);
    EndRow();
    RowSeparator();
    ImGui::TextUnformatted(tr("Mostrar", "Show"));
    struct Flag { bool* v; const char* label; };
    const Flag flags[] = {{&o.showStats, tr("Estadísticas FPS", "FPS statistics")}, {&o.showGraph, tr("Gráfico de tiempos", "Frame time graph")},
                          {&o.showApp, tr("App y API", "App and API")},             {&o.showCpu, "CPU"},
                          {&o.showGpu, "GPU"},                                       {&o.showRam, "RAM / VRAM"},
                          {&o.showCores, tr("Núcleos", "Cores")},                   {&o.showNames, tr("Nombres de CPU/GPU", "CPU/GPU names")}};
    float widestFlag = 0;
    for (const auto& f : flags) widestFlag = std::max(widestFlag, ImGui::CalcTextSize(f.label).x);
    if (ImGui::BeginTable("ovshow", FitColumns(4, widestFlag + ImGui::GetFrameHeight() + 28 * s), ImGuiTableFlags_SizingStretchSame)) {
        for (const auto& f : flags) {
            ImGui::TableNextColumn();
            Check(f.label, f.v);
        }
        ImGui::EndTable();
    }
    EndCard();

    Section(tr("Apariencia", "Appearance"));
    BeginCard("ovlook");
    BeginRow(ICON_FONT, tr("Fuente", "Font"), nullptr, 380 * s);
    FontFamilyCombo("##ovfont", o.font, RowControlWidth());
    SliderU("##ovfs", o.fontSize, 70, 160, "%d %%", RowControlWidth(), OverlayConfig{}.fontSize);
    EndRow();
    RowSeparator();
    BeginRow(ICON_COLOR, tr("Fondo", "Background"), tr("Color, opacidad, desenfoque y redondeo del panel.", "Panel colour, opacity, blur and roundness."),
             380 * s);
    ColorSwatch("bg", "", o.bg);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    SliderU("##ovop", o.opacity, 0, 100, tr("opacidad %d %%", "opacity %d %%"), -FLT_MIN, OverlayConfig{}.opacity);
    EndRow();
    BeginRow(nullptr, tr("Desenfoque del fondo", "Background blur"),
             tr("Efecto acrílico/mica detrás del panel, en pantalla y en el vídeo. 0 = sin desenfoque.",
                "Acrylic/mica effect behind the panel, on screen and in the video. 0 = no blur."),
             260 * s);
    SliderU("##ovblur", o.blur, 0, 40, "%d px", 260 * s, OverlayConfig{}.blur);
    EndRow();
    BeginRow(nullptr, tr("Esquinas", "Corners"), nullptr, 260 * s);
    SliderU("##ovrad", o.radius, 0, 24, "%d px", 260 * s, OverlayConfig{}.radius);
    EndRow();
    RowSeparator();
    ImGui::TextUnformatted(tr("Colores", "Colours"));
    struct C { const char* id; const char* label; uint32_t* v; };
    const C cols[] = {{"t", tr("Texto", "Text"), &o.text},          {"l", tr("Etiquetas", "Labels"), &o.label},
                      {"f", "FPS", &o.fpsColor},                     {"c", "CPU", &o.cpuColor},
                      {"g", "GPU", &o.gpuColor},                     {"r", "RAM", &o.ramColor},
                      {"gr", tr("Gráfico", "Graph"), &o.graph},     {"ok", tr("Bien", "Good"), &o.good},
                      {"w", tr("Aviso", "Warning"), &o.warn},       {"b", tr("Crítico / tirón", "Critical / stutter"), &o.bad}};
    float widestCol = 0;
    for (const auto& c : cols) widestCol = std::max(widestCol, ImGui::CalcTextSize(c.label).x);
    if (ImGui::BeginTable("ovcol", FitColumns(3, widestCol + ImGui::GetFrameHeight() + 28 * s), ImGuiTableFlags_SizingStretchSame)) {
        for (const auto& c : cols) {
            ImGui::TableNextColumn();
            ColorSwatch(c.id, c.label, *c.v);
        }
        ImGui::EndTable();
    }
    ImGui::Dummy(ImVec2(0, 4 * s));
    if (ImGui::Button((std::string(ICON_REFRESH "  ") + tr("Restablecer apariencia", "Reset appearance")).c_str())) {
        const OverlayConfig d;
        o.font = d.font; o.fontSize = d.fontSize; o.bg = d.bg; o.opacity = d.opacity; o.blur = d.blur; o.radius = d.radius;
        o.text = d.text; o.label = d.label; o.fpsColor = d.fpsColor; o.cpuColor = d.cpuColor; o.gpuColor = d.gpuColor;
        o.ramColor = d.ramColor; o.graph = d.graph; o.good = d.good; o.warn = d.warn; o.bad = d.bad;
    }
    EndCard();

    Section(tr("Umbrales de color", "Colour thresholds"));
    BeginCard("ovthr");
    BeginRow(nullptr, tr("FPS bajos", "Low FPS"), tr("Por debajo del primero: crítico; del segundo: aviso.", "Below the first: critical; below the second: warning."),
             300 * s);
    SliderU("##fpsbad", o.fpsBad, 5, 240, tr("crítico < %d", "critical < %d"), 300 * s, OverlayConfig{}.fpsBad);
    SliderU("##fpswarn", o.fpsWarn, 10, 360, tr("aviso < %d", "warning < %d"), 300 * s, OverlayConfig{}.fpsWarn);
    EndRow();
    BeginRow(nullptr, tr("Temperatura", "Temperature"), tr("CPU y GPU, en °C.", "CPU and GPU, in °C."), 300 * s);
    SliderU("##tw", o.tempWarn, 40, 105, tr("aviso ≥ %d", "warning ≥ %d"), 300 * s, OverlayConfig{}.tempWarn);
    SliderU("##th", o.tempHot, 50, 115, tr("crítico ≥ %d", "critical ≥ %d"), 300 * s, OverlayConfig{}.tempHot);
    EndRow();
    BeginRow(nullptr, tr("Uso alto", "High usage"), tr("Uso de CPU/GPU que se marca en color de aviso.", "CPU/GPU usage shown in the warning colour."), 300 * s);
    SliderU("##lw", o.loadWarn, 50, 100, "%d %%", 300 * s, OverlayConfig{}.loadWarn);
    EndRow();
    BeginRow(nullptr, tr("Tirones (stutter)", "Stutter"),
             tr("Un fotograma que tarda más que este % de la media se marca en rojo en el gráfico.",
                "A frame that takes longer than this % of the average is drawn red in the graph."),
             300 * s);
    SliderU("##st", o.stutter, 120, 400, "%d %%", 300 * s, OverlayConfig{}.stutter);
    EndRow();
    EndCard();

    const OverlayData d = g.tel.Snapshot();
    Section(tr("Fuentes de datos", "Data sources"));
    BeginCard("srcs");
    const std::wstring etw = g.tel.EtwStatus();
    BeginRow(ICON_CHART, tr("FPS de la aplicación", "Application FPS"),
             etw.empty() ? tr("Eventos Present de DXGI / Direct3D 9 (ETW). Si no hay, se usan los cambios del contenido capturado.",
                              "DXGI / Direct3D 9 Present events (ETW). Without them, changes of the captured content are used.")
                         : U(etw).c_str(),
             120 * s);
    ImGui::TextColored(etw.empty() ? T.success : T.warning, "%s", etw.empty() ? tr("Activo", "Active") : tr("No disponible", "Unavailable"));
    EndRow();
    if (etw.find(L"not allowed") != std::wstring::npos)
        AdminRestartRow(tr("FPS de la aplicación por eventos Present", "Application FPS from Present events"),
                        tr("Windows solo deja leer estos eventos (ETW) a administradores o a miembros del grupo «Usuarios del "
                           "registro de rendimiento».",
                           "Windows only lets administrators or members of the \"Performance Log Users\" group read these events (ETW)."),
                        s);
    RowSeparator();
    const std::string sens = d.sensors.externalSource.empty()
                                 ? tr("No detectado. Para temperaturas y consumo de la CPU activa PawnIO en Hardware, o abre HWiNFO64 "
                                      "(\"Shared Memory Support\") o LibreHardwareMonitor.",
                                      "Not found. For CPU temperatures and power enable PawnIO in Hardware, or open HWiNFO64 "
                                      "(\"Shared Memory Support\") or LibreHardwareMonitor.")
                                 : std::string(tr("Leyendo de ", "Reading from ")) + U(d.sensors.externalSource) + ".";
    BeginRow(ICON_CHIP, tr("Sensores (temperaturas, vatios)", "Sensors (temperatures, watts)"), sens.c_str(), 120 * s);
    ImGui::TextColored(d.sensors.externalSource.empty() ? T.warning : T.success, "%s",
                       d.sensors.externalSource.empty() ? tr("Parcial", "Partial") : tr("Completo", "Complete"));
    EndRow();
    EndCard();

    Section(tr("Valores en vivo", "Live values"));
    BeginCard("live");
    const FrameMetrics& f = d.frames;
    if (f.valid) {
        ImGui::PushFont(fontSubtitle);
        ImGui::Text("%.0f FPS   %.2f ms", f.fps, f.frameMs);
        ImGui::PopFont();
        ImGui::TextDisabled("%s  ·  %s%s%s", U(f.app).c_str(), f.fromApp ? tr("presentaciones de la app", "app presents") : tr("cambios de la captura", "capture changes"),
                            f.api.empty() ? "" : "  ·  ", U(f.api).c_str());
        ImGui::Text("AVG %.0f   MIN %.0f   MAX %.0f   1%% %.0f   0.1%% %.0f", f.avgFps, f.minFps, f.maxFps, f.low1, f.low01);
        if (f.history.size() > 1)
            ImGui::PlotLines("##ft", f.history.data(), static_cast<int>(f.history.size()), 0, tr("tiempo de fotograma (ms)", "frame time (ms)"), 0.0f,
                             FLT_MAX, ImVec2(-FLT_MIN, 60 * s));
    } else {
        ImGui::TextDisabled("%s", tr("FPS: esperando una aplicación en primer plano que dibuje fotogramas…", "FPS: waiting for a foreground application that draws frames…"));
    }
    RowSeparator();
    const SensorSnapshot& sn = d.sensors;
    const char* use = tr("uso", "usage");
    const char* clk = tr("reloj", "clock");
    ImGui::Text("CPU  %s", U(sn.cpuName).c_str());
    ImGui::TextDisabled("   %s %s   %s %s   %s   %s", use, F(sn.cpuUsage, "%.0f %%").c_str(), clk, F(sn.cpuMhz < 0 ? -1 : sn.cpuMhz / 1000, "%.2f GHz").c_str(),
                        F(sn.cpuWatts, "%.0f W").c_str(), F(sn.cpuTempC, "%.0f °C").c_str());
    ImGui::Text("GPU  %s", U(sn.gpuName).c_str());
    ImGui::TextDisabled("   %s %s   %s %s   %s   %s   VRAM %.1f / %.1f GB", use, F(sn.gpuUsage, "%.0f %%").c_str(), clk,
                        F(sn.gpuMhz < 0 ? -1 : sn.gpuMhz / 1000, "%.2f GHz").c_str(), F(sn.gpuWatts, "%.0f W").c_str(), F(sn.gpuTempC, "%.0f °C").c_str(),
                        sn.vramUsed / 1073741824.0, sn.vramTotal / 1073741824.0);
    ImGui::Text("RAM  %.1f / %.1f GB", sn.ramUsed / 1073741824.0, sn.ramTotal / 1073741824.0);
    if (!sn.cores.empty() &&
        ImGui::BeginTable("cores", FitColumns(8, ImGui::CalcTextSize("E10 100% 100°").x + 24 * s), ImGuiTableFlags_SizingStretchSame)) {
        for (const auto& c : sn.cores) {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", U(c.label).c_str());
            ImGui::SameLine();
            ImGui::Text("%s %s", F(c.usage, "%.0f%%").c_str(), c.tempC >= 0 ? F(c.tempC, "%.0f°").c_str() : "");
        }
        ImGui::EndTable();
    }
    EndCard();
}

// ------------------------------------------------------------------ Input & cursor page

void PageInput() {
    const float s = S();
    InputOverlayConfig& in = g.s.input;

    Section(tr("Teclas y ratón en pantalla", "Keys and mouse on screen"));
    BeginCard("keys");
    const std::string desc = std::string(tr("Muestra las teclas, combinaciones, clics y rueda en tiempo real. Nada se guarda. Atajo: ",
                                            "Shows keys, shortcuts, clicks and the wheel in real time. Nothing is stored. Shortcut: ")) +
                             HotkeyText(g.s.hotkeys[kHkInputOverlay]);
    BeginRow(ICON_KEYBOARD, tr("Mostrar en pantalla", "Show on screen"), desc.c_str(), 44 * s);
    Toggle("##ins", &in.screen);
    EndRow();
    RowSeparator();
    BeginRow(ICON_VIDEO, tr("Incluir en el vídeo", "Include in the video"), tr("Dibuja el panel dentro de la grabación.", "Draws the panel into the recording."),
             44 * s);
    Toggle("##inv", &in.video);
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Teclado", "Keyboard"), nullptr, 44 * s);
    Toggle("##ink", &in.keys);
    EndRow();
    BeginRow(nullptr, tr("Solo combinaciones", "Shortcuts only"),
             tr("Muestra Ctrl/Alt/Win + tecla, nunca el texto que escribes (útil para no mostrar contraseñas).",
                "Shows Ctrl/Alt/Win + key, never the text you type (useful to keep passwords off screen)."),
             44 * s);
    Toggle("##inc", &in.combosOnly);
    EndRow();
    BeginRow(ICON_MOUSE, tr("Botones del ratón", "Mouse buttons"), nullptr, 44 * s);
    Toggle("##inm", &in.mouse);
    EndRow();
    BeginRow(nullptr, tr("Rueda / desplazamiento", "Wheel / scroll"), nullptr, 44 * s);
    Toggle("##inw", &in.scroll);
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Escala", "Scale"), nullptr, 260 * s);
    SliderU("##insc", in.scale, 50, 300, "%d %%", 260 * s, InputOverlayConfig{}.scale);
    EndRow();
    BeginRow(nullptr, tr("Tiempo visible", "Visible for"), tr("Cuánto queda una tecla tras soltarla.", "How long a key stays after release."), 260 * s);
    SliderU("##infade", in.fadeMs, 400, 5000, "%d ms", 260 * s, InputOverlayConfig{}.fadeMs);
    EndRow();
    RowSeparator();
    PlacementRow("##inplace", in.place, s);
    RowSeparator();
    EditPanelsRow(s);
    EndCard();

    Section(tr("Puntero del ratón en la grabación", "Mouse pointer in the recording"));
    BeginCard("cursor");
    CursorModeControl(-1);
    ImGui::Dummy(ImVec2(0, 2 * s));
    ImGui::TextDisabled("%s", CursorModeText(g.s.cursor));
    ImGui::TextDisabled("%s", tr("Se puede cambiar mientras se graba.", "Can be changed while recording."));
    RowSeparator();
    ClickEffectRow(s, false);
    EndCard();
}

// ------------------------------------------------------------------ Hotkeys page

void PageHotkeys() {
    const float s = S();
    BeginCard("hkinfo");
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("%s", tr("Funcionan en todo Windows, también con un juego en primer plano. Pulsa Cambiar y luego la combinación "
                                 "(con Ctrl, Alt, Mayús o Win); Esc cancela.",
                                 "They work everywhere in Windows, also with a game in front. Press Change, then the combination "
                                 "(with Ctrl, Alt, Shift or Win); Esc cancels."));
    ImGui::PopTextWrapPos();
    EndCard();

    struct Group { const char* title; std::vector<std::pair<HotkeyId, const char*>> keys; };
    const Group groups[] = {
        {tr("Grabación", "Recording"), {{kHkToggle, ICON_RECORD}, {kHkPause, ICON_PAUSE}, {kHkScreenshot, ICON_CAMERA}}},
        {tr("Audio", "Audio"), {{kHkMic, ICON_MIC}, {kHkSound, ICON_VOLUME}, {kHkAppSound, ICON_APP}}},
        {tr("Overlays en pantalla", "On-screen overlays"), {{kHkOverlay, ICON_CHART}, {kHkInputOverlay, ICON_KEYBOARD}}},
        {tr("Ventana", "Window"), {{kHkShowApp, ICON_APP}, {kHkControlBar, ICON_RECORD}}},
    };
    for (const Group& gr : groups) {
        Section(gr.title);
        BeginCard(gr.title);
        bool first = true;
        for (const auto& [id, icon] : gr.keys) {
            if (!first) RowSeparator();
            first = false;
            ImGui::PushID(id);
            const Hotkey& h = g.s.hotkeys[id];
            const bool listening = g.listening == id;
            int dup = -1;   // same combination on another action
            for (int j = 0; j < kHkCount; ++j)
                if (j != id && h.vk && g.s.hotkeys[j].vk == h.vk && g.s.hotkeys[j].modifiers == h.modifiers) dup = j;
            std::string state;
            if (listening) state = tr("Pulsa la combinación…", "Press the combination…");
            else if (!h.vk) state = tr("Sin asignar", "Not assigned");
            else if (dup >= 0) state = std::string(ICON_WARNING " ") + tr("Repetido con: ", "Same as: ") + HotkeyName(static_cast<HotkeyId>(dup));
            else if (g.hotkeyFailed[id]) state = std::string(ICON_WARNING " ") + tr("Otra aplicación ya usa esta combinación", "Another application already uses it");
            else state = std::string(ICON_CHECK " ") + tr("Activo", "Active");
            // the combination's box grows with its text (long names, big text)
            const std::string keyText = listening ? tr("…", "…") : (h.vk ? HotkeyText(h) : std::string(tr("—", "—")));
            const float pad = ImGui::GetStyle().FramePadding.x * 2 + 8 * s, sp = ImGui::GetStyle().ItemSpacing.x;
            const float changeW = std::max(110 * s, std::max(ImGui::CalcTextSize(tr("Cancelar", "Cancel")).x, ImGui::CalcTextSize(tr("Cambiar", "Change")).x) + pad);
            const float delW = ImGui::GetFrameHeight() + 16 * s;
            const float keyW = std::max(170 * s, ImGui::CalcTextSize(keyText.c_str()).x + pad);
            BeginRow(icon, HotkeyName(id), state.c_str(), keyW + changeW + delW + 2 * sp);
            const bool oneLine = RowControlWidth() >= keyW + changeW + delW + 2 * sp - 1;   // else the box on a line of its own
            ImGui::Button(keyText.c_str(), ImVec2(oneLine ? RowControlWidth() - changeW - delW - 2 * sp : RowControlWidth(), 0));
            if (oneLine) ImGui::SameLine();
            if (ImGui::Button(listening ? tr("Cancelar", "Cancel") : tr("Cambiar", "Change"), ImVec2(changeW, 0))) g.listening = listening ? -1 : id;
            ImGui::SameLine();
            ImGui::BeginDisabled(!h.vk || listening);
            if (ImGui::Button(ICON_DELETE "##clr", ImVec2(-FLT_MIN, 0))) {
                g.s.hotkeys[id] = Hotkey{};
                RegisterHotkeys();
                g.s.Save();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Quitar el atajo", "Remove the shortcut"));
            EndRow();
            ImGui::PopID();
        }
        EndCard();
    }
    ImGui::Dummy(ImVec2(0, 6 * s));
    if (ImGui::Button((std::string(ICON_REFRESH "  ") + tr("Restablecer los atajos predeterminados", "Restore the default shortcuts")).c_str())) {
        const Settings defaults;
        for (int i = 0; i < kHkCount; ++i) g.s.hotkeys[i] = defaults.hotkeys[i];
        g.listening = -1;
        RegisterHotkeys();
        g.s.Save();
    }
}

// ------------------------------------------------------------------ Tools page

// A row of buttons that pick one value; the selected one is drawn in the accent colour. Returns true on a click.
// GIF export options (Tools > Export, "GIF").
void GifRows(bool busy, float s) {
    if (g.exportProbePath != g.exportInput) {
        g.exportProbePath = g.exportInput;
        g.exportProbe = g.exportInput.empty() ? VideoProbe{} : ProbeVideo(g.exportInput);
        g.exportGifStart = 0;
        g.exportGifLength = 0;
    }
    const VideoProbe& vp = g.exportProbe;
    GifOptions& o = g.s.gif;
    const GifOptions def{};
    const float W = 430 * s;
    ImGui::BeginDisabled(busy);

    if (!g.exportInput.empty() && !vp.ok) {
        BeginRow(nullptr, tr("Vídeo", "Video"), nullptr, W);
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(T.danger, ICON_WARNING "  %s", U(vp.error).c_str());
        ImGui::PopTextWrapPos();
        EndRow();
        RowSeparator();
    } else if (vp.ok) {
        char info[160];
        snprintf(info, sizeof info, "%u×%u · %.1f s%s%s", vp.width, vp.height, vp.duration,
                 vp.fps > 0 ? (" · " + std::to_string(static_cast<int>(std::lround(vp.fps))) + " fps").c_str() : "",
                 vp.hdr ? tr(" · HDR (se convierte a SDR)", " · HDR (tone-mapped to SDR)") : "");
        BeginRow(nullptr, tr("Vídeo de origen", "Source video"), info, W);
        EndRow();
        RowSeparator();
    }

    // part of the video
    BeginRow(nullptr, tr("Tramo", "Range"),
             tr("Desde qué segundo y cuántos segundos convertir (duración 0 = hasta el final).",
                "From which second and how many seconds to convert (length 0 = to the end)."),
             W);
    {
        const float maxT = vp.duration > 0 ? static_cast<float>(vp.duration) : 36000.0f;
        DragF("##gstart", g.exportGifStart, 0.1f, 0.0f, maxT, tr("desde %.1f s", "from %.1f s"), W, 0.0f);
        DragF("##glen", g.exportGifLength, 0.1f, 0.0f, maxT,
              g.exportGifLength > 0 ? tr("durante %.1f s", "for %.1f s") : tr("hasta el final", "to the end"), W, 0.0f);
    }
    EndRow();
    RowSeparator();

    // size
    uint32_t ow = 0, oh = 0;
    GifOutputSize(vp.width, vp.height, o.height, ow, oh);
    BeginRow(nullptr, tr("Resolución", "Resolution"),
             tr("Alto del GIF; el ancho sigue la proporción del vídeo. Nunca mayor que el original.",
                "GIF height; the width follows the video's aspect. Never larger than the original."),
             W);
    {
        std::vector<std::pair<uint32_t, std::string>> items{{0u, tr("Original", "Original")}};
        for (uint32_t h : {720u, 540u, 480u, 360u, 240u, 160u}) items.push_back({h, std::to_string(h) + "p"});
        static bool custom = false;
        constexpr uint32_t kOther = UINT32_MAX;
        const bool preset = std::any_of(items.begin(), items.end(), [&](const auto& it) { return it.first == o.height; });
        if (!preset) custom = true;
        items.push_back({kOther, tr("Otro", "Other")});
        uint32_t pick = custom ? kOther : o.height;
        if (ValueChips("gh", pick, items, W, 4)) {
            custom = pick == kOther;
            if (custom) { if (!o.height) o.height = oh ? oh : 300; }   // "Other": start from the current size
            else o.height = pick;
        }
        if (custom) {
            int h = static_cast<int>(o.height);
            if (ValueField("##gcustom", h, 16, 8192, 160 * s, "%d", 10, 100)) o.height = static_cast<uint32_t>(h);
            ImGui::SameLine();
        }
        if (vp.ok) ImGui::TextDisabled("→  %u × %u px", ow, oh);
    }
    EndRow();
    RowSeparator();

    // frames
    const double seconds = vp.duration > 0 ? std::max(0.0, (g.exportGifLength > 0 ? std::min<double>(g.exportGifLength, vp.duration - g.exportGifStart)
                                                                                    : vp.duration - g.exportGifStart))
                                           : 0.0;
    const uint32_t frames = GifFrameCount(o, seconds);
    {
        std::string desc = tr("Fotogramas por segundo del GIF. El formato llega a 100; hasta 50 se ve bien en todas partes, y los que "
                              "dividen 100 (50, 25, 20…) dan a cada fotograma la misma duración.",
                              "GIF frames per second. The format goes up to 100; up to 50 plays right everywhere, and rates that "
                              "divide 100 (50, 25, 20…) give every frame the same duration.");
        if (vp.ok) {
            char b[160];
            snprintf(b, sizeof b, tr("  ·  %u fotogramas, %.1f s de reproducción", "  ·  %u frames, %.1f s of playback"), frames,
                     frames / static_cast<double>(o.fps));
            desc += b;
        }
        BeginRow(nullptr, tr("Fotogramas por segundo", "Frames per second"), desc.c_str(), W);
        // The recording's presets that fit a GIF: the display's divisors and the common rates (plus the
        // GIF-friendly ones). Above 50 fps: faint, most decoders slow them down.
        auto tipFor = [](double f) -> std::string {
            if (f > kGifSafeFps)
                return tr("Más de 50: navegadores y Discord lo reproducen lento; solo algunos visores lo respetan",
                          "Above 50: browsers and Discord play it slowly; only some viewers honour it");
            if (std::fabs(100.0 / f - std::round(100.0 / f)) > 0.01)
                return tr("No divide 100: los fotogramas duran 1/100 s más o menos alternadamente",
                          "Does not divide 100: frames alternately last 1/100 s more or less");
            return std::string();
        };
        auto chips = [&](const char* id, const std::vector<double>& rates) {
            std::vector<std::pair<double, std::string>> items;
            std::vector<bool> dim;
            std::vector<std::string> tips;
            for (double f : rates) {
                items.push_back({f, RateText(f)});
                dim.push_back(f > kGifSafeFps);
                tips.push_back(tipFor(f));
            }
            ValueChips(id, o.fps, items, W, 0, &dim, &tips);
        };
        const uint32_t di = ActiveDisplayIndex();
        const uint32_t hz = di < g.displays.size() ? g.displays[di].refreshHz : 0;
        if (hz) {
            std::vector<double> even;
            for (uint32_t n = 1; n <= 12 && even.size() < 6; ++n)
                if (hz % n == 0 && hz / n >= 10 && hz / n <= kGifMaxFps) even.push_back(hz / n);
            if (!even.empty()) {
                ImGui::PushFont(fontSmall);
                ImGui::TextColored(T.textDim, tr("Divisores de tu monitor (%u Hz)", "Divisors of your display (%u Hz)"), hz);
                ImGui::PopFont();
                chips("##gfpseven", even);
            }
        }
        ImGui::PushFont(fontSmall);
        ImGui::TextColored(T.textDim, "%s", tr("Habituales", "Common"));
        ImGui::PopFont();
        chips("##gfpscommon", {10, 15, 20, 25, 30, 50, 60, 100});
        SliderF("##gfpss", o.fps, 1, kGifMaxFps, "%g fps", W, def.fps);
        EndRow();
        if (o.fps > kGifSafeFps) {
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(T.warning, ICON_WARNING "  %s",
                               tr("Más de 50 fps: el GIF usa fotogramas de 1/100 s, que los navegadores, Discord y la mayoría de "
                                  "las apps muestran como 1/10 s (se ve lento y a tirones). Úsalo solo para visores que respetan "
                                  "1/100 s.",
                                  "Above 50 fps: the GIF uses 1/100 s frames, which browsers, Discord and most apps show as 1/10 s "
                                  "(it plays slowly and choppily). Use it only for viewers that honour 1/100 s."));
            ImGui::PopTextWrapPos();
        }
    }
    RowSeparator();
    BeginRow(nullptr, tr("Velocidad", "Speed"),
             tr("Más del 100 % acelera el GIF (y necesita menos fotogramas para el mismo tramo).",
                "Above 100 % the GIF plays faster (and needs fewer frames for the same range)."),
             W);
    SliderU("##gspeed", o.speed, 25, 400, "%d %%", W, def.speed);
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Límite de fotogramas", "Frame limit"),
             tr("Corta el GIF al llegar a este número de fotogramas (0 = sin límite).", "Stops the GIF at this many frames (0 = no limit)."), W);
    {
        int m = static_cast<int>(o.maxFrames);
        if (ValueField("##gmax", m, 0, 100000, 160 * s, "%d", 10, 100)) o.maxFrames = static_cast<uint32_t>(m);
        ImGui::SameLine();
        ImGui::TextDisabled("%s", o.maxFrames ? "" : tr("sin límite", "no limit"));
    }
    EndRow();
    RowSeparator();

    // quality / compression
    BeginRow(nullptr, tr("Calidad y compresión", "Quality and compression"),
             tr("Atajos que ajustan colores, paleta, tramado y tolerancia (abajo se puede afinar cada uno).",
                "Shortcuts that set colours, palette, dithering and tolerance (each one can be tuned below)."),
             W);
    {
        struct Preset { const char* name; uint32_t colors; GifPalette pal; GifDither dither; uint32_t tol; };
        const Preset presets[] = {
            {tr("Máxima", "Best"), 256, GifPalette::PerFrame, GifDither::FloydSteinberg, 0},
            {tr("Alta", "High"), 256, GifPalette::Global, GifDither::FloydSteinberg, 4},
            {tr("Equilibrada", "Balanced"), 128, GifPalette::Global, GifDither::Ordered, 8},
            {tr("Ligera", "Small"), 64, GifPalette::Global, GifDither::Ordered, 14},
            {tr("Mínima", "Smallest"), 32, GifPalette::Global, GifDither::None, 24},
        };
        uint32_t cur = UINT32_MAX;
        std::vector<std::pair<uint32_t, std::string>> items;
        for (uint32_t i = 0; i < std::size(presets); ++i) {
            const Preset& p = presets[i];
            if (o.colors == p.colors && o.palette == p.pal && o.dither == p.dither && o.tolerance == p.tol) cur = i;
            items.push_back({i, p.name});
        }
        if (ValueChips("gpreset", cur, items, W, 5) && cur < std::size(presets)) {
            const Preset& p = presets[cur];
            o.colors = p.colors;
            o.palette = p.pal;
            o.dither = p.dither;
            o.tolerance = p.tol;
        }
    }
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Colores", "Colours"),
             tr("Hasta 256 por paleta (uno se reserva para la transparencia entre fotogramas). Menos colores = archivo más pequeño.",
                "Up to 256 per palette (one is kept for transparency between frames). Fewer colours = smaller file."),
             W);
    SliderU("##gcolors", o.colors, 2, 256, tr("%d colores", "%d colours"), W, def.colors);
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Paleta", "Palette"),
             o.palette == GifPalette::Global ? tr("Una paleta para todo el GIF, calculada con todos los fotogramas: colores estables y archivo más pequeño.",
                                                  "One palette for the whole GIF, built from every frame: steady colours and a smaller file.")
                                             : tr("Una paleta por fotograma: mejor color si la escena cambia mucho, archivo algo mayor.",
                                                  "A palette per frame: better colour when the scene changes a lot, slightly bigger file."),
             W);
    SegmentedEnum("gpal", o.palette, {tr("Global", "Global"), tr("Por fotograma", "Per frame")}, W);
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Tramado", "Dithering"),
             o.dither == GifDither::None ? tr("Sin tramado: zonas planas y el archivo más pequeño; los degradados muestran bandas.",
                                              "No dithering: flat areas and the smallest file; gradients show bands.")
             : o.dither == GifDither::FloydSteinberg ? tr("Difusión de error: los degradados más suaves.", "Error diffusion: the smoothest gradients.")
                                                     : tr("Patrón ordenado (Bayer): estable entre fotogramas, comprime mejor que la difusión.",
                                                          "Ordered pattern (Bayer): stable between frames, compresses better than diffusion."),
             W);
    SegmentedEnum("gdither", o.dither, {tr("Ninguno", "None"), "Floyd–Steinberg", tr("Ordenado", "Ordered")}, W);
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Tolerancia entre fotogramas", "Frame-to-frame tolerance"),
             tr("Compresión con pérdida: los píxeles que cambian menos que esto no se redibujan. 0 = sin pérdida; 8-16 reduce mucho el tamaño en grabaciones de pantalla.",
                "Lossy compression: pixels that change less than this are not redrawn. 0 = lossless; 8-16 shrinks screen recordings a lot."),
             W);
    SliderU("##gtol", o.tolerance, 0, 48, "%d", W, def.tolerance);
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Repetición", "Looping"), tr("Cuántas veces se reproduce.", "How many times it plays."), W);
    {
        uint32_t mode = o.loops == 0 ? 0 : o.loops == 1 ? 1 : 2;
        if (ValueChips("gloop", mode, {{0u, tr("Infinita", "Forever")}, {1u, tr("Una vez", "Once")}, {2u, tr("N veces", "N times")}}, W, 3))
            o.loops = mode == 0 ? 0 : mode == 1 ? 1 : 3;
        if (mode == 2) {
            int n = static_cast<int>(o.loops);
            if (ValueField("##gloops", n, 2, 65535, 160 * s, "%d", 1, 5)) o.loops = static_cast<uint32_t>(n);
            ImGui::SameLine();
            ImGui::TextDisabled("%s", tr("veces", "times"));
        }
    }
    EndRow();
    ImGui::EndDisabled();
}

void PageTools() {
    const float s = S();
    Section(tr("Captura de pantalla", "Screenshot"));
    BeginCard("shot");
    const std::string desc = std::string(tr("Un fotograma de la pantalla o ventana elegida, con el puntero según su ajuste. Durante una grabación se toma del vídeo. Atajo: ",
                                            "One frame of the chosen screen or window, with the pointer as configured. While recording it is taken from the video. Shortcut: ")) +
                             HotkeyText(g.s.hotkeys[kHkScreenshot]);
    BeginRow(ICON_CAMERA, tr("Capturar ahora", "Capture now"), desc.c_str(), 200 * s);
    ImGui::BeginDisabled(g.shotPending || g.shotJob.valid());
    if (AccentButton((std::string(ICON_CAMERA "  ") + tr("Capturar", "Capture")).c_str(), ImVec2(200 * s, 0))) TakeScreenshotNow();
    ImGui::EndDisabled();
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Formato", "Format"),
             tr("PNG: sin pérdidas. JPEG: más pequeño. Las capturas HDR se convierten a SDR.", "PNG: lossless. JPEG: smaller. HDR shots are tone-mapped to SDR."),
             200 * s);
    int fmt = g.s.screenshotPng ? 0 : 1;
    const char* fmts[] = {"PNG", "JPEG"};
    if (Segmented("sfmt", &fmt, fmts, 2, 200 * s)) g.s.screenshotPng = fmt == 0;
    EndRow();
    ScreenshotFeedback();
    EndCard();

    Section(tr("Exportar y extraer", "Export and extract"));
    BeginCard("export");
    const bool busy = g.exportJob.valid();
    BeginRow(ICON_FOLDER, tr("Archivo", "File"),
             g.exportInput.empty() ? tr("Una grabación (MP4, MPG, TS, M4A…). No se modifica: se crean archivos nuevos a su lado.",
                                        "A recording (MP4, MPG, TS, M4A…). It is not changed: new files are written next to it.")
                                   : U(g.exportInput).c_str(),
             300 * s);
    ImGui::BeginDisabled(busy);
    if (ImGui::Button(tr("Elegir…", "Choose…"), ImVec2(std::max(145 * s, ImGui::CalcTextSize(tr("Elegir…", "Choose…")).x + 24 * s), 0))) {
        std::wstring f;
        if (PickMediaFile(f)) { g.exportInput = f; g.exportHasResult = false; }
    }
    SameLineIfFits(tr("Última grabación", "Last recording"));
    const std::wstring last = g.rec.CurrentFile();
    ImGui::BeginDisabled(last.empty() || g.rec.IsRecording());
    if (ImGui::Button(tr("Última grabación", "Last recording"), ImVec2(-FLT_MIN, 0))) { g.exportInput = last; g.exportHasResult = false; }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Qué exportar", "What to export"),
             g.exportWhat == ExportWhat::AudioTracks ? tr("Cada pista de audio en su propio archivo (mezcla, micrófono, juego…).",
                                                          "Every audio track in its own file (mix, microphone, game…).")
             : g.exportWhat == ExportWhat::AudioChannels ? tr("Cada canal (L, R, C, LFE…) de cada pista en un WAV mono.",
                                                              "Every channel (L, R, C, LFE…) of every track as a mono WAV.")
             : g.exportWhat == ExportWhat::VideoOnly ? tr("Solo la imagen, copiada sin volver a codificar (sin pérdida, instantáneo).",
                                                          "The picture only, copied without re-encoding (lossless, instant).")
             : g.exportWhat == ExportWhat::VideoWithAc3 ? tr("El vídeo copiado tal cual y cada pista de audio convertida a AC-3 (Dolby Digital), en un archivo nuevo.",
                                                             "The video copied as is and every audio track converted to AC-3 (Dolby Digital), in a new file.")
                                                          : tr("Un GIF animado del vídeo o de un tramo, con resolución, fotogramas, colores y compresión a elegir.",
                                                               "An animated GIF of the video or a part of it, with the resolution, frames, colours and compression you choose."),
             600 * s);
    ImGui::BeginDisabled(busy);
    SegmentedEnum("exwhat", g.exportWhat,
                  {tr("Pistas de audio", "Audio tracks"), tr("Canales separados", "Separate channels"), tr("Solo vídeo", "Video only"),
                   tr("Vídeo + AC-3", "Video + AC-3"), "GIF"},
                  600 * s);
    ImGui::EndDisabled();
    EndRow();
    if (g.exportWhat == ExportWhat::AudioTracks) {
        BeginRow(nullptr, tr("Formato de audio", "Audio format"), nullptr, 300 * s);
        ImGui::BeginDisabled(busy);
        ComboEnum("##exfmt", g.exportFormat,
                  {AudioFileName(AudioFileFormat::M4A_AAC), AudioFileName(AudioFileFormat::M4A_ALAC), AudioFileName(AudioFileFormat::FLAC),
                   AudioFileName(AudioFileFormat::WAV), AudioFileName(AudioFileFormat::MP3), AudioFileName(AudioFileFormat::AC3)},
                  300 * s);
        ImGui::EndDisabled();
        EndRow();
    }
    if ((g.exportWhat == ExportWhat::AudioTracks && g.exportFormat == AudioFileFormat::AC3) || g.exportWhat == ExportWhat::VideoWithAc3)
        Ac3BitrateRow("##ac3kbps", g.exportAc3Kbps, busy, s);
    if (g.exportWhat == ExportWhat::Gif) {
        RowSeparator();
        GifRows(busy, s);
    }
    RowSeparator();
    ImGui::BeginDisabled(busy || g.exportInput.empty());
    if (AccentButton((std::string(ICON_DOWNLOAD "  ") + tr("Exportar", "Export")).c_str(), ImVec2(200 * s, 0))) StartExport();
    ImGui::EndDisabled();
    if (busy) {
        ImGui::SameLine();
        ImGui::ProgressBar(g.exportProgress->load(), ImVec2(-FLT_MIN, 0));
    } else if (g.exportHasResult) {
        ImGui::SameLine();
        if (g.exportLast.ok) {
            if (ImGui::Button((std::string(ICON_FOLDER "  ") + tr("Abrir carpeta", "Open folder")).c_str())) {
                const std::wstring& f = g.exportLast.files.front();
                const std::wstring args = L"/select,\"" + f + L"\"";
                ShellExecuteW(g.hwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            }
            ImGui::TextColored(T.success, "%s %zu %s", tr("Listo:", "Done:"), g.exportLast.files.size(), tr("archivo(s)", "file(s)"));
            ImGui::PushFont(fontSmall);
            if (!g.exportLast.note.empty()) ImGui::TextDisabled("%s", U(g.exportLast.note).c_str());
            for (const auto& f : g.exportLast.files) ImGui::TextDisabled("%s", U(f).c_str());
            ImGui::PopFont();
        } else {
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(T.danger, ICON_WARNING "  %s", U(g.exportLast.error).c_str());
            ImGui::PopTextWrapPos();
        }
    }
    EndCard();
}

// ------------------------------------------------------------------ Settings page

void PageSettings() {
    const float s = S();
    Section(tr("Aplicación", "Application"));
    BeginCard("app");
    BeginRow(ICON_GLOBE, tr("Idioma", "Language"), tr("De la aplicación y de los overlays.", "For the app and the overlays."), 240 * s);
    {
        int idx = g.s.language == "es" ? 1 : g.s.language == "en" ? 2 : 0;
        const std::vector<std::string> names{tr("Automático (Windows)", "Automatic (Windows)"), "Español", "English"};
        if (ComboStrings("##lang", idx, names, 240 * s)) {
            g.s.language = idx == 1 ? "es" : idx == 2 ? "en" : "auto";
            RequestUiRebuild();
            g.s.Save();
        }
    }
    EndRow();
    RowSeparator();
    BeginRow(ICON_COLOR, tr("Aspecto", "Skin"),
             tr("OpenREC: grafito y rojo. Windows: tema claro/oscuro y color de énfasis del sistema.",
                "OpenREC: graphite and red. Windows: system light/dark theme and accent colour."),
             240 * s);
    if (SegmentedEnum("skin", g.s.skin, {"OpenREC", "Windows"}, 240 * s)) {
        RequestUiRebuild();
        g.s.Save();
    }
    EndRow();
    RowSeparator();
    BeginRow(nullptr, tr("Escala de la interfaz", "Interface scale"), tr("Sobre la escala de Windows del monitor.", "On top of the Windows scale of the monitor."),
             240 * s);
    static uint32_t pendingScale = 0;
    if (!pendingScale) pendingScale = g.s.uiScale;
    bool commitScale = false;   // rebuild once the value is final (slider released, typed or reset)
    SliderU("##uiscale", pendingScale, 75, 200, "%d %%", 240 * s, 100, &commitScale);
    if (commitScale) {
        g.s.uiScale = pendingScale;
        RequestUiRebuild();
        g.s.Save();
    } else if (!ImGui::IsAnyItemActive()) {
        pendingScale = g.s.uiScale;
    }
    EndRow();
    BeginRow(ICON_FONT, tr("Tamaño del texto", "Text size"), nullptr, 240 * s);
    static uint32_t pendingFont = 0;
    if (!pendingFont) pendingFont = g.s.uiFontSize;
    bool commitFont = false;   // rebuild once the value is final (slider released, typed or reset)
    SliderU("##uifont", pendingFont, 80, 150, "%d %%", 240 * s, 100, &commitFont);
    if (commitFont) {
        g.s.uiFontSize = pendingFont;
        RequestUiRebuild();
        g.s.Save();
    } else if (!ImGui::IsAnyItemActive()) {
        pendingFont = g.s.uiFontSize;
    }
    EndRow();
    EndCard();

    Section(tr("Archivos", "Files"));
    BeginCard("out");
    OutputFolderRow(s);
    const std::string settingsDesc =
        (PortableMode() ? std::string(tr("Los ajustes se guardan junto a OpenREC.exe: ", "Settings are kept next to OpenREC.exe: ")) : std::string()) +
        U(SettingsFilePath());
    BeginRow(ICON_SETTINGS, PortableMode() ? tr("Modo portable", "Portable mode") : tr("Archivo de ajustes", "Settings file"),
             settingsDesc.c_str(), 250 * s);
    if (ImGui::Button(tr("Mostrar", "Show"), ImVec2(-FLT_MIN, 0))) {
        const std::wstring args = L"/select,\"" + SettingsFilePath() + L"\"";
        ShellExecuteW(g.hwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    }
    EndRow();
    EndCard();

    Section(tr("Barra de grabación", "Recording bar"));
    BeginCard("bar");
    ControlBarRows();
    {
        auto& slots = g.s.barActions;
        bool changed = false;
        RowSeparator();
        ImGui::TextDisabled("%s", tr("Pausar y Detener están siempre. Los accesos rápidos van a continuación, en este orden, y se "
                                     "pueden usar en mitad de la grabación. Pasa el ratón por la barra para ver qué hace cada uno.",
                                     "Pause and Stop are always there. The quick actions follow, in this order, and work in the "
                                     "middle of a recording. Hover the bar to see what each one does."));
        int remove = -1, up = -1;
        for (int i = 0; i < static_cast<int>(slots.size()); ++i) {
            ImGui::PushID(1000 + i);
            RowSeparator();
            const std::string icon = ToUtf8(std::wstring(1, BarActionGlyph(slots[i])));
            BeginRow(icon.c_str(), BarActionName(slots[i]), BarActionDesc(slots[i]), 140 * s);
            const float bw = 40 * s;
            ImGui::BeginDisabled(i == 0);
            if (ImGui::Button("\xEE\x9C\x8E##up", ImVec2(bw, 0))) up = i;   // E70E chevron up
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Mover a la izquierda", "Move left"));
            ImGui::SameLine();
            ImGui::BeginDisabled(i + 1 == static_cast<int>(slots.size()));
            if (ImGui::Button("\xEE\x9C\x8D##down", ImVec2(bw, 0))) up = i + 1;   // E70D chevron down
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Mover a la derecha", "Move right"));
            ImGui::SameLine();
            if (ImGui::Button(ICON_DELETE "##rm", ImVec2(bw, 0))) remove = i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Quitar de la barra", "Remove from the bar"));
            EndRow();
            ImGui::PopID();
        }
        if (up > 0) { std::swap(slots[up - 1], slots[up]); changed = true; }
        if (remove >= 0) { slots.erase(slots.begin() + remove); changed = true; }

        RowSeparator();
        BeginRow(ICON_ADD, tr("Añadir acceso rápido", "Add a quick action"),
                 slots.size() >= kMaxBarActions ? tr("La barra ya tiene el máximo de 8.", "The bar already has the maximum of 8.") : nullptr,
                 300 * s);
        ImGui::BeginDisabled(slots.size() >= kMaxBarActions);
        ImGui::SetNextItemWidth(190 * s);
        if (ImGui::BeginCombo("##addslot", tr("Elegir…", "Choose…"))) {
            for (int a = 0; a < static_cast<int>(BarAction::Count); ++a) {
                const BarAction act = static_cast<BarAction>(a);
                if (std::find(slots.begin(), slots.end(), act) != slots.end()) continue;
                const std::string label = ToUtf8(std::wstring(1, BarActionGlyph(act))) + "   " + BarActionName(act);
                if (ImGui::Selectable(label.c_str())) { slots.push_back(act); changed = true; }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", BarActionDesc(act));
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Restablecer", "Reset"), ImVec2(-FLT_MIN, 0))) {
            slots = Settings{}.barActions;
            changed = true;
        }
        EndRow();
        if (changed) g.s.Save();   // a visible bar picks the new list up on its next refresh
    }
    EndCard();

    Section(tr("Comportamiento", "Behaviour"));
    BeginCard("beh");
    {
        BeginRow(ICON_WINDOW, tr("Al cerrar la ventana (X)", "When closing the window (X)"),
                 g.s.closeToTray ? tr("OpenREC sigue en la bandeja con los atajos activos. Para salir: clic derecho en el icono → Salir.",
                                      "OpenREC stays in the tray with its shortcuts working. To exit: right-click the icon → Exit.")
                                 : tr("OpenREC se cierra del todo (si está grabando, guarda la grabación).",
                                      "OpenREC exits completely (a running recording is saved)."),
                 300 * s);
        int close = g.s.closeToTray ? 0 : 1;
        const char* closeOpts[] = {tr("Enviar a la bandeja", "Send to tray"), tr("Salir de OpenREC", "Exit OpenREC")};
        if (Segmented("closeopt", &close, closeOpts, 2, 300 * s)) { g.s.closeToTray = close == 0; g.s.Save(); }
        EndRow();
        RowSeparator();
        BeginRow(nullptr, tr("Al minimizar", "When minimising"),
                 g.s.minimizeToTray ? tr("La ventana desaparece de la barra de tareas y queda solo el icono de la bandeja.",
                                         "The window leaves the taskbar; only the tray icon remains.")
                                    : tr("Como cualquier ventana: queda en la barra de tareas.", "Like any window: it stays on the taskbar."),
                 300 * s);
        int mini = g.s.minimizeToTray ? 1 : 0;
        const char* miniOpts[] = {tr("Barra de tareas", "Taskbar"), tr("Bandeja", "Tray")};
        if (Segmented("miniopt", &mini, miniOpts, 2, 300 * s)) { g.s.minimizeToTray = mini == 1; g.s.Save(); }
        EndRow();
        RowSeparator();
        BeginRow(ICON_PLAY, tr("Iniciar con Windows", "Start with Windows"),
                 tr("Arranca oculto en la bandeja al iniciar sesión, listo para los atajos.",
                    "Starts hidden in the tray when you sign in, ready for the shortcuts."),
                 44 * s);
        bool startup = StartWithWindows();
        if (Toggle("##startup", &startup)) SetStartWithWindows(startup);
        EndRow();
    }
    EndCard();
}

// ------------------------------------------------------------------ Hardware page

// ---- detected system, benchmark and recommendation (Hardware page and the first-start dialog)

// One detected component as a tile: icon in a tinted circle, small caption, name, details.
// Cuts UTF-8 text to fit `maxW` pixels in `font`, ending in "…".
std::string Ellipsize(ImFont* font, const std::string& text, float maxW) {
    auto width = [&](const std::string& t) { return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, t.c_str()).x; };
    if (width(text) <= maxW) return text;
    std::string t = text;
    while (!t.empty()) {
        size_t n = t.size() - 1;   // drop one whole code point
        while (n > 0 && (static_cast<unsigned char>(t[n]) & 0xC0) == 0x80) --n;
        t.erase(n);
        while (!t.empty() && t.back() == ' ') t.pop_back();
        const std::string cand = t + "…";
        if (width(cand) <= maxW) return cand;
    }
    return "…";
}

void ComponentTile(const char* icon, const char* caption, const std::string& title, const std::string& detail, float w) {
    const float s = S();
    const float h = std::max(84 * s, 26 * s + fontSmall->FontSize * 2 + fontBody->FontSize + 10 * s);   // taller with bigger text
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), Col(T.card), 10 * s);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), Col(T.cardBorder), 10 * s);
    const ImVec2 c(p.x + 42 * s, p.y + h * 0.5f);
    dl->AddCircleFilled(c, 23 * s, Col(T.accent, 0.16f), 32);
    ImGui::PushFont(fontIconLarge);
    const ImVec2 isz = ImGui::CalcTextSize(icon);
    dl->AddText(ImVec2(c.x - isz.x * 0.5f, c.y - isz.y * 0.5f), Col(T.accent), icon);
    ImGui::PopFont();
    const float tx = p.x + 80 * s;
    const float room = p.x + w - 14 * s - tx;
    dl->PushClipRect(ImVec2(tx - 4 * s, p.y), ImVec2(p.x + w - 12 * s, p.y + h), true);
    dl->AddText(fontSmall, fontSmall->FontSize, ImVec2(tx, p.y + 13 * s), Col(T.textDim), Ellipsize(fontSmall, caption, room).c_str());
    dl->AddText(fontBody, fontBody->FontSize, ImVec2(tx, p.y + 13 * s + fontSmall->FontSize + 3 * s), Col(T.text),
                Ellipsize(fontBody, title, room).c_str());
    dl->AddText(fontSmall, fontSmall->FontSize, ImVec2(tx, p.y + 13 * s + fontSmall->FontSize + fontBody->FontSize + 7 * s), Col(T.textDim),
                Ellipsize(fontSmall, detail, room).c_str());
    dl->PopClipRect();
    ImGui::Dummy(ImVec2(w, h));
}

std::string VramText(uint64_t bytes) {
    char b[48];
    if (bytes >= (1ull << 30)) snprintf(b, sizeof(b), "%.0f GB VRAM", bytes / 1073741824.0);
    else snprintf(b, sizeof(b), "%llu MB VRAM", static_cast<unsigned long long>(bytes >> 20));
    return b;
}

// Grid of the detected CPU, display, GPUs, memory and encoders.
void DetectedTiles() {
    const float s = S();
    struct TileData { const char* icon; const char* caption; std::string title, detail; };
    std::vector<TileData> tiles;

    const CpuTopology& c = g.cpu;
    std::string cpuDetail;
    if (!c.Arch().empty()) cpuDetail = U(c.Arch()) + "  ·  ";
    cpuDetail += std::to_string(c.cores) + tr(" núcleos · ", " cores · ") + std::to_string(c.threads) + tr(" hilos", " threads");
    if (c.eCores) cpuDetail += "  ·  " + std::to_string(c.pCores) + "P + " + std::to_string(c.eCores) + "E";
    if (c.l3Groups > 1) cpuDetail += "  ·  " + std::to_string(c.l3Groups) + " CCD" + (c.x3d ? " · 3D V-Cache" : "");
    cpuDetail += "  ·  " + U(c.Simd());
    tiles.push_back({ICON_CHIP, tr("Procesador", "Processor"), U(c.name), cpuDetail});

    const uint32_t di = ActiveDisplayIndex();
    if (di < g.displays.size()) {
        const DisplayInfo& d = g.displays[di];
        tiles.push_back({ICON_MONITOR, tr("Pantalla que se graba", "Recorded display"),
                         std::to_string(d.width) + "×" + std::to_string(d.height) + "  ·  " + std::to_string(d.refreshHz) + " Hz",
                         (d.hdr ? std::string("HDR  ·  ") : d.hdrCapable ? std::string(tr("HDR apagado  ·  ", "HDR off  ·  ")) : std::string()) +
                             U(d.adapterName)});
    }
    for (const auto& gpu : g.hw.gpus) {
        std::string enc;
        for (const auto& e : g.hw.encoders)
            if (e.hardware && e.usable && e.adapterLuid == gpu.luid) enc += (enc.empty() ? "" : " / ") + U(ShortName(e.codec));
        tiles.push_back({ICON_VIDEO, tr("Tarjeta gráfica", "Graphics card"), U(gpu.name),
                         VramText(gpu.dedicatedVram) +
                             (enc.empty() ? std::string() : std::string(tr("  ·  codifica ", "  ·  encodes ")) + enc)});
    }
    MEMORYSTATUSEX ms{sizeof(ms)};
    if (GlobalMemoryStatusEx(&ms)) {
        char b[64];
        snprintf(b, sizeof(b), "%.0f GB", ms.ullTotalPhys / 1073741824.0);
        tiles.push_back({ICON_APP, tr("Memoria", "Memory"), b,
                         std::string(tr("En uso: ", "In use: ")) + std::to_string(ms.dwMemoryLoad) + " %"});
    }
    auto layout = [](uint32_t ch) -> std::string {
        switch (ch) {
        case 1: return tr("mono", "mono");
        case 2: return tr("estéreo", "stereo");
        case 6: return "5.1";
        case 8: return "7.1";
        default: return std::to_string(ch) + tr(" canales", " channels");
        }
    };
    auto audioTile = [&](const std::vector<AudioDeviceInfo>& list, const char* icon, const char* caption) {
        const AudioDeviceInfo* def = nullptr;
        for (const auto& d : list)
            if (d.isDefault) def = &d;
        if (!def && !list.empty()) def = &list.front();
        if (!def) {
            tiles.push_back({icon, caption, tr("Ninguno", "None"), ""});
            return;
        }
        std::string detail = std::to_string(def->channels) +
                             (def->channels == 1 ? tr(" canal · ", " channel · ") : tr(" canales · ", " channels · ")) + layout(def->channels);
        if (list.size() > 1) detail += "  ·  " + std::to_string(list.size() - 1) + tr(" más", " more");
        tiles.push_back({icon, caption, U(def->name), detail});
    };
    audioTile(g.renders, ICON_VOLUME, tr("Salida de audio (predeterminada)", "Audio output (default)"));
    audioTile(g.captures, ICON_MIC, tr("Micrófono (predeterminado)", "Microphone (default)"));
    int hwEnc = 0, swEnc = 0;
    for (const auto& e : g.hw.encoders)
        if (e.usable) (e.hardware ? hwEnc : swEnc) += 1;
    tiles.push_back({ICON_BOLT, tr("Codificadores de vídeo", "Video encoders"),
                     Probing() ? std::string(tr("Comprobando…", "Checking…"))
                               : std::to_string(hwEnc) + tr(" por hardware", " hardware"),
                     std::to_string(swEnc) + tr(" por software (CPU)", " software (CPU)")});

    const float gap = 12 * s;
    const float avail = ImGui::GetContentRegionAvail().x;
    const int cols = avail > 620 * s ? 2 : 1;
    const float w = (avail - gap * (cols - 1)) / cols;
    for (size_t i = 0; i < tiles.size(); ++i) {
        if (i % cols) ImGui::SameLine(0, gap);
        ComponentTile(tiles[i].icon, tiles[i].caption, tiles[i].title, tiles[i].detail, w);
        if ((i % cols) == static_cast<size_t>(cols - 1) || i + 1 == tiles.size()) ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y));
    }
}

// Benchmark progress / results / recommendation. The run button is drawn by the caller.
void BenchmarkResults() {
    const float s = S();
    if (BenchmarkRunning()) {
        ImGui::ProgressBar(g.benchProgress->load(), ImVec2(-1, 0), tr("Midiendo codificadores…", "Measuring encoders…"));
        return;
    }
    if (!g.benchHasResult) return;
    const BenchResult& r = g.benchLast;
    if (ImGui::BeginTable("bench", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        for (const auto& e : r.encoders) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (e.key == r.rec.encoderKey) ImGui::TextColored(T.accent, "%s", "\xE2\x97\x8F");
            ImGui::TableNextColumn();
            ImGui::Text("%s  %s", U(ShortName(e.codec)).c_str(), U(e.name).c_str());
            ImGui::TableNextColumn();
            if (e.fps > 0) ImGui::Text("%.0f fps  @ %u×%u", e.fps, e.width, e.height);
            else ImGui::TextColored(T.danger, "%s", e.error.empty() ? "—" : U(e.error).c_str());
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("%s %.0f M %s  ·  %.1f s", tr("Mezcla de audio:", "Audio mixing:"), r.mixMsamples, tr("muestras/s por hilo", "samples/s per thread"),
                        r.seconds);
    ImGui::Dummy(ImVec2(0, 4 * s));
    if (r.ok) {
        ImGui::PushFont(fontSubtitle);
        ImGui::TextUnformatted(tr("Recomendado", "Recommended"));
        ImGui::PopFont();
        ImGui::PushTextWrapPos(0);
        for (const auto& n : r.rec.notes) ImGui::BulletText("%s", U(n).c_str());
        ImGui::PopTextWrapPos();
        if (g.benchApplied) ImGui::TextColored(T.success, "%s", tr("Ajustes aplicados.", "Settings applied."));
    } else {
        if (r.rec.notes.empty()) ImGui::TextColored(T.warning, "%s", tr("No se encontró ningún codificador que funcione.", "No working encoder was found."));
        for (const auto& n : r.rec.notes) ImGui::TextColored(T.warning, "%s", U(n).c_str());
    }
}

bool CanApplyBenchmark() { return g.benchHasResult && g.benchLast.ok && !g.benchApplied && !BenchmarkRunning(); }

void ApplyBenchmark() {
    ApplyRecommendation(g.benchLast.rec, g.s);
    g.s.Save();
    g.benchApplied = true;
}

void PerformanceCard() {
    const float s = S();
    Section(tr("Rendimiento y ajustes recomendados", "Performance and recommended settings"));
    BeginCard("perf");
    DetectedTiles();
    BenchmarkResults();
    if (!BenchmarkRunning()) {
        if (Probing()) {
            ImGui::TextDisabled("%s", tr("Esperando a que termine la detección de codificadores…", "Waiting for the encoder detection to finish…"));
        } else {
            if (CanApplyBenchmark()) {
                if (AccentButton(tr("Aplicar ajustes recomendados", "Apply recommended settings"))) ApplyBenchmark();
                ImGui::SameLine();
            }
            ImGui::BeginDisabled(g.rec.IsRecording());
            if (g.benchHasResult ? ImGui::Button(tr("Repetir benchmark", "Run again"))
                                 : AccentButton(tr("Iniciar benchmark", "Start benchmark")))
                StartBenchmark();
            ImGui::EndDisabled();
        }
    }
    RowSeparator();
    BeginRow(ICON_BOLT, tr("Optimización de CPU", "CPU optimisation"),
             tr("Evita que Windows frene OpenREC en segundo plano (EcoQoS) y, en Ryzen con varios CCD, mantiene sus hilos en el CCD que "
                "el juego usa menos (el que no tiene 3D V-Cache en los X3D).",
                "Keeps Windows from throttling OpenREC in the background (EcoQoS) and, on Ryzen with several CCDs, keeps its threads on the "
                "CCD the game uses least (the one without 3D V-Cache on X3D parts)."),
             44 * s);
    if (Toggle("##cputune", &g.s.cpuTuning)) {
        ApplyCpuPolicy();
        g.s.Save();
    }
    EndRow();
    if (!g.cpuTuningText.empty()) ImGui::TextDisabled("%s", U(g.cpuTuningText).c_str());
    EndCard();
}

// Welcome dialog on the first start: detected components, then the user chooses to start the
// benchmark or skip it. Nothing runs until "Start" is pressed.
void FirstRunDialog() {
    if (!g.firstRunOpen) return;
    const float s = S();
    if (!ImGui::IsPopupOpen("##welcome")) ImGui::OpenPopup("##welcome");
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize(ImVec2(std::min(ds.x - 40 * s, 900 * s), 0), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, ds.y - 40 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(32 * s, 28 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12 * s);
    auto close = [] {
        g.firstRunOpen = false;
        g.s.firstRunDone = true;
        g.s.Save();
        ImGui::CloseCurrentPopup();
    };
    if (ImGui::BeginPopupModal("##welcome", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        Logo(fontTitle->FontSize * 1.2f);
        ImGui::SameLine(0, 14 * s);
        ImGui::PushFont(fontTitle);
        ImGui::TextUnformatted(tr("Bienvenido a Open", "Welcome to Open"));
        ImGui::SameLine(0, 0);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.898f, 0.282f, 0.302f, 1));   // REC in record red
        ImGui::TextUnformatted(tr("GRAB", "REC"));
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 2 * s));
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", tr("Esto es lo que encontramos en tu equipo. Si quieres, un benchmark de unos segundos mide qué codificador "
                                     "graba más rápido tu pantalla y te propone resolución, fps, códec y bitrate. Puedes repetirlo cuando "
                                     "quieras en Hardware.",
                                     "This is what was found on your PC. If you like, a benchmark of a few seconds measures which encoder "
                                     "records your display fastest and proposes resolution, fps, codec and bitrate. You can run it again "
                                     "any time from Hardware."));
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 10 * s));
        ImGui::PushFont(fontSubtitle);
        ImGui::TextUnformatted(tr("Componentes detectados", "Detected components"));
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 2 * s));
        DetectedTiles();
        if (BenchmarkRunning() || g.benchHasResult) {
            ImGui::Dummy(ImVec2(0, 6 * s));
            BenchmarkResults();
        }
        ImGui::Dummy(ImVec2(0, 10 * s));

        // ---- buttons, right-aligned: primary action last
        const float bw = 200 * s, bh = 0;
        const ImGuiStyle& st = ImGui::GetStyle();
        if (BenchmarkRunning()) {
            ImGui::TextDisabled("%s", tr("Midiendo… no cierres la ventana.", "Measuring… do not close the window."));
        } else if (Probing()) {
            ImGui::TextDisabled("%s", tr("Preparando los codificadores…", "Getting the encoders ready…"));
            ImGui::SameLine(ImGui::GetContentRegionMax().x - bw);
            if (ImGui::Button(tr("Omitir", "Skip"), ImVec2(bw, bh))) close();
        } else if (!g.benchHasResult) {
            ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - bw * 2 - st.ItemSpacing.x);
            if (ImGui::Button(tr("Omitir", "Skip"), ImVec2(bw, bh))) close();
            ImGui::SameLine();
            if (AccentButton(tr("Iniciar benchmark", "Start benchmark"), ImVec2(bw, bh))) StartBenchmark();
        } else {
            const bool canApply = CanApplyBenchmark();
            ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - bw * (canApply ? 2 : 1) - (canApply ? st.ItemSpacing.x : 0));
            if (ImGui::Button(canApply ? tr("Cerrar sin aplicar", "Close without applying") : tr("Cerrar", "Close"), ImVec2(bw, bh))) close();
            if (canApply) {
                ImGui::SameLine();
                if (AccentButton(tr("Aplicar y cerrar", "Apply and close"), ImVec2(bw, bh))) {
                    ApplyBenchmark();
                    close();
                }
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
}

// CPU temperatures / power through PawnIO (elevated helper process).
void SensorsCard() {
    const float s = S();
    Section(tr("Sensores de CPU (PawnIO)", "CPU sensors (PawnIO)"));
    BeginCard("pawnio");
    const pawn::State st = pawn::GetState();
    const char* desc = tr("Temperatura por núcleo, del paquete y consumo en vatios de la CPU sin HWiNFO, mediante el driver firmado PawnIO.",
                          "Per-core and package temperature and CPU power in watts without HWiNFO, through the signed PawnIO driver.");
    switch (st) {
    case pawn::State::Unsupported:
        BeginRow(ICON_CHIP, tr("No disponible", "Not available"),
#if defined(_M_X64)
                 tr("Este procesador no tiene un módulo PawnIO (se necesita Intel o AMD Ryzen).",
                    "This CPU has no PawnIO module (Intel or AMD Ryzen needed)."),
#else
                 tr("Solo en la versión de 64 bits de OpenREC. Puedes usar HWiNFO o LibreHardwareMonitor.",
                    "Only in the 64-bit build of OpenREC. HWiNFO or LibreHardwareMonitor still work."),
#endif
                 10 * s);
        EndRow();
        break;
    case pawn::State::NotInstalled:
        BeginRow(ICON_DOWNLOAD, tr("PawnIO no está instalado", "PawnIO is not installed"), desc, 300 * s);
        if (AccentButton(tr("Descargar instalador", "Download installer"), ImVec2(300 * s, 0)))
            ShellExecuteW(nullptr, L"open", pawn::InstallerUrl(), nullptr, nullptr, SW_SHOWNORMAL);
        EndRow();
        RowSeparator();
        ImGui::TextDisabled("%s", tr("Al terminar la instalación esta tarjeta cambia sola. Fuente: pawnio.eu (namazso).",
                                     "Once it is installed this card updates by itself. Source: pawnio.eu (namazso)."));
        break;
    case pawn::State::Stopped:
    case pawn::State::Failed:
        BeginRow(ICON_BOLT, tr("Activar sensores", "Enable sensors"),
                 tr("Windows pedirá permiso de administrador una vez: PawnIO solo acepta procesos elevados. Se abre un pequeño proceso "
                    "auxiliar que solo lee temperaturas y energía y se cierra con OpenREC.",
                    "Windows asks for administrator permission once: PawnIO only accepts elevated processes. A small helper process "
                    "that only reads temperatures and energy starts and closes with OpenREC."),
                 300 * s);
        if (AccentButton(st == pawn::State::Failed ? tr("Reintentar", "Retry") : tr("Activar", "Enable"), ImVec2(300 * s, 0))) pawn::Start();
        EndRow();
        if (st == pawn::State::Failed) ImGui::TextColored(T.danger, "%s", U(pawn::LastError()).c_str());
        AdminRestartRow(tr("O abre OpenREC como administrador", "Or run OpenREC as administrator"),
                        tr("Los sensores se activan sin más avisos de UAC mientras siga abierto.",
                           "The sensors then start without further UAC prompts while it stays open."),
                        s);
        break;
    case pawn::State::Starting:
        BeginRow(ICON_BOLT, tr("Iniciando…", "Starting…"), tr("Acepta el aviso de Control de cuentas de usuario.", "Accept the User Account Control prompt."), 10 * s);
        EndRow();
        break;
    case pawn::State::Running: {
        PawnReading r;
        const bool have = pawn::Read(r);
        BeginRow(ICON_CHIP, tr("Activo", "Running"), desc, 300 * s);
        if (SubtleButton(tr("Detener", "Stop"), ImVec2(300 * s, 0))) pawn::Stop();
        EndRow();
        if (have) {
            RowSeparator();
            auto temp = [](float c) { return c >= 0 ? std::to_string(static_cast<int>(std::lround(c))) + " °C" : std::string("—"); };
            auto watts = [](float w) {
                if (w < 0) return std::string("—");
                char b[32];
                snprintf(b, sizeof(b), "%.1f W", w);
                return std::string(b);
            };
            ImGui::Text("%s  ·  %s %s  ·  %s %s  ·  %s %s", U(r.vendor).c_str(), r.vendor == L"AMD" ? "Tctl/Tdie" : tr("Paquete", "Package"),
                        temp(r.packageTempC).c_str(), tr("Paquete", "Package"), watts(r.packageWatts).c_str(), tr("Núcleos", "Cores"),
                        watts(r.coresWatts).c_str());
            if (r.tjMaxC > 0) {
                ImGui::SameLine();
                ImGui::TextDisabled("  ·  TjMax %.0f °C", r.tjMaxC);
            }
            std::string line;
            for (size_t i = 0; i < r.coreTempC.size(); ++i)
                line += (i ? "   " : "") + std::to_string(i) + ": " + temp(r.coreTempC[i]);
            for (size_t i = 0; i < r.ccdTempC.size(); ++i)
                line += (i ? "   " : "") + std::string("CCD") + std::to_string(i + 1) + ": " + temp(r.ccdTempC[i]);
            if (!line.empty()) {
                ImGui::PushTextWrapPos(0);
                ImGui::TextDisabled("%s", line.c_str());
                ImGui::PopTextWrapPos();
            }
        }
        break;
    }
    }
    if (st != pawn::State::Unsupported && st != pawn::State::NotInstalled) {
        RowSeparator();
        BeginRow(nullptr, tr("Activar al abrir OpenREC", "Enable when OpenREC starts"),
                 tr("Muestra el aviso de administrador en cada inicio.", "Shows the administrator prompt at every start."), 44 * s);
        if (Toggle("##pawnauto", &g.s.pawnioAutoStart)) g.s.Save();
        EndRow();
    }
    EndCard();
}

void PageHardware() {
    const uint32_t di = ActiveDisplayIndex();
    const uint64_t displayLuid = di < g.displays.size() ? g.displays[di].adapterLuid : 0;
    PerformanceCard();
    SensorsCard();
    Section(tr("GPUs", "GPUs"));
    BeginCard("gpus");
    for (const auto& gpu : g.hw.gpus)
        ImGui::Text(ICON_CHIP "   %s   ·   %s   ·   %llu MB VRAM", U(gpu.name).c_str(), U(ToString(gpu.vendor)).c_str(),
                    (unsigned long long)(gpu.dedicatedVram >> 20));
    EndCard();

    Section(tr("Pantallas", "Displays"));
    BeginCard("disps");
    for (const auto& d : g.displays)
        ImGui::Text(ICON_MONITOR "   %s   ·   %u×%u @ %u Hz%s   ·   %s", U(d.name).c_str(), d.width, d.height, d.refreshHz,
                    d.hdr ? "   HDR" : d.hdrCapable ? tr("   (HDR apagado)", "   (HDR off)") : "", U(d.adapterName).c_str());
    EndCard();

    Section(tr("Codificadores de vídeo", "Video encoders"));
    BeginCard("encs");
    if (ImGui::BeginTable("enc", 2, ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("codec", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("HEVC  ").x + 2 * ImGui::GetStyle().CellPadding.x);   // "H.264", "HEVC", "AV1" on one line
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch);   // long names wrap
        for (const auto& e : g.hw.encoders) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(U(ShortName(e.codec)).c_str());
            ImGui::TableNextColumn();
            if (!e.usable) ImGui::PushStyleColor(ImGuiCol_Text, T.textFaint);
            ImGui::TextUnformatted(EncoderLabel(e, displayLuid).c_str());
            if (!e.usable) ImGui::PopStyleColor();
        }
        ImGui::EndTable();
    }
    if (Probing()) ImGui::TextDisabled("%s", tr("Probando cada codificador…", "Testing every encoder…"));
    ImGui::BeginDisabled(g.rec.IsRecording() || Probing());
    if (ImGui::Button((std::string(ICON_REFRESH "  ") + tr("Volver a detectar", "Detect again")).c_str())) {
        DetectHardware(g.hw);
        StartProbe();
        RefreshDevices();
    }
    ImGui::EndDisabled();
    EndCard();
}

// Bottom of the navigation column: user presets (whole configuration under a name) and the
// settings file import / export.
void NavFooter(float s) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const float need = ImGui::GetFontSize() + st.ItemSpacing.y + 3 * ImGui::GetFrameHeightWithSpacing() + 18 * s +
                       (g.settingsIoMessage.empty() ? 0 : ImGui::GetFontSize() + st.ItemSpacing.y);
    const float avail = ImGui::GetContentRegionAvail().y;
    if (avail > need) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + avail - need);
    else ImGui::Dummy(ImVec2(0, 8 * s));
    const bool busy = g.rec.IsRecording() || g.countdownActive;
    const float x0 = ImGui::GetCursorPosX() + 6 * s;
    const float w = ImGui::GetContentRegionAvail().x - 12 * s;

    static std::vector<std::wstring> presets;
    static double listedAt = -10;
    if (ImGui::GetTime() - listedAt > 2.0) {
        presets = ListPresets();
        listedAt = ImGui::GetTime();
    }
    static char nameBuf[64] = "";
    static bool renaming = false;
    auto askName = [&](bool rename) {
        renaming = rename;
        const std::string cur = rename ? U(g.s.preset) : std::string();
        strncpy_s(nameBuf, cur.c_str(), _TRUNCATE);
        ImGui::OpenPopup("##presetname");
    };

    ImGui::SetCursorPosX(x0);
    ImGui::PushFont(fontSmall);
    ImGui::TextDisabled("%s", tr("PRESET", "PRESET"));
    ImGui::PopFont();
    ImGui::SetCursorPosX(x0);
    ImGui::BeginDisabled(busy);
    ImGui::SetNextItemWidth(w);
    const bool isDefault = g.s.preset == kDefaultPreset;
    const char* defaultName = tr("Predeterminado", "Default");
    const std::string current = g.s.preset.empty() ? std::string(tr("Sin preset", "No preset")) : isDefault ? std::string(defaultName) : U(g.s.preset);
    if (ImGui::BeginCombo("##preset", current.c_str())) {
        if (ImGui::Selectable(defaultName, isDefault)) LoadDefaultPreset();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Configuración neutral para grabar apps y pantalla: pantalla completa, H.264 a 60 fps, sin "
                                       "captura de juego, VRR, métricas ni overlays. Mantiene idioma, aspecto, carpeta, bandeja y atajos.",
                                       "Neutral setup for recording apps and the screen: full display, H.264 at 60 fps, no game "
                                       "capture, VRR, metrics or overlays. Keeps language, look, folder, tray and hotkeys."));
        ImGui::Separator();
        for (const auto& p : presets)
            if (ImGui::Selectable(U(p).c_str(), p == g.s.preset)) LoadPreset(p);
        if (presets.empty())
            ImGui::TextDisabled("%s", tr("Aún no hay presets propios: créalo con + debajo.", "No presets of your own yet: create one with + below."));
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("Toda la configuración guardada con un nombre. Elegir uno la aplica al instante.",
                                   "The whole configuration saved under a name. Picking one applies it at once."));
    // save (overwrite) · new · rename · delete
    const float bw = (w - 3 * st.ItemSpacing.x) / 4;
    const bool has = !g.s.preset.empty() && !isDefault;   // the built-in one cannot be overwritten, renamed or deleted
    ImGui::SetCursorPosX(x0);
    ImGui::BeginDisabled(!has);
    if (ImGui::Button(ICON_SAVE "##psave", ImVec2(bw, 0))) {
        SavePreset(g.s.preset);
        listedAt = -10;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Guardar los cambios en este preset", "Save the changes to this preset"));
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(ICON_ADD "##pnew", ImVec2(bw, 0))) askName(false);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Nuevo preset con la configuración actual", "New preset from the current settings"));
    ImGui::SameLine();
    ImGui::BeginDisabled(!has);
    if (ImGui::Button(ICON_EDIT "##pren", ImVec2(bw, 0))) askName(true);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Renombrar", "Rename"));
    ImGui::SameLine();
    if (ImGui::Button(ICON_DELETE "##pdel", ImVec2(bw, 0))) ImGui::OpenPopup("##presetdel");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Eliminar", "Delete"));
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    // name dialog (new / rename)
    if (ImGui::BeginPopup("##presetname")) {
        ImGui::TextUnformatted(renaming ? tr("Nuevo nombre del preset", "New name of the preset") : tr("Nombre del preset", "Preset name"));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(260 * s);
        const bool enter = ImGui::InputText("##pname", nameBuf, sizeof(nameBuf), ImGuiInputTextFlags_EnterReturnsTrue);
        const std::wstring name = FromUtf8(nameBuf);
        bool exists = false;
        for (const auto& p : presets) exists |= _wcsicmp(p.c_str(), name.c_str()) == 0 && !(renaming && p == g.s.preset);
        if (exists) ImGui::TextColored(T.warning, "%s", renaming ? tr("Ya existe un preset con ese nombre.", "A preset with that name exists.")
                                                                 : tr("Ya existe: se reemplazará.", "It exists: it will be replaced."));
        ImGui::BeginDisabled(name.empty() || (renaming && exists));
        if (AccentButton(tr("Guardar", "Save"), ImVec2(120 * s, 0)) || (enter && !name.empty() && !(renaming && exists))) {
            if (renaming) RenamePreset(g.s.preset, name);
            else SavePreset(name);
            listedAt = -10;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancelar", "Cancel"), ImVec2(120 * s, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##presetdel")) {
        ImGui::Text(tr("¿Eliminar el preset \"%s\"?", "Delete the preset \"%s\"?"), U(g.s.preset).c_str());
        ImGui::TextDisabled("%s", tr("La configuración actual no cambia.", "The current settings do not change."));
        if (ImGui::Button(tr("Eliminar", "Delete"), ImVec2(120 * s, 0))) {
            DeletePreset(g.s.preset);
            listedAt = -10;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancelar", "Cancel"), ImVec2(120 * s, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // import / export the settings file
    ImGui::Dummy(ImVec2(0, 6 * s));
    const float hw = (w - st.ItemSpacing.x) / 2;
    ImGui::SetCursorPosX(x0);
    ImGui::BeginDisabled(busy);
    if (ImGui::Button((std::string(ICON_DOWNLOAD " ") + tr("Importar", "Import")).c_str(), ImVec2(hw, 0))) ImportSettingsFile();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("Reemplaza toda la configuración por la de un .ini exportado.", "Replaces every setting with those of an exported .ini."));
    ImGui::SameLine();
    if (ImGui::Button((std::string(ICON_UPLOAD " ") + tr("Exportar", "Export")).c_str(), ImVec2(hw, 0))) ExportSettingsFile();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Guarda toda la configuración en un .ini (otro PC, copia de seguridad).",
                                   "Saves every setting to an .ini (another PC, a backup)."));
    if (!g.settingsIoMessage.empty()) {
        ImGui::SetCursorPosX(x0);
        ImGui::PushFont(fontSmall);
        const std::string msg = std::string(g.settingsIoOk ? ICON_CHECK " " : ICON_WARNING " ") + g.settingsIoMessage;
        ImGui::TextColored(g.settingsIoOk ? T.success : T.danger, "%s", Ellipsize(fontSmall, msg, w).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", g.settingsIoMessage.c_str());
        ImGui::PopFont();
    }
}

const char* PageTitle(Page p) {
    switch (p) {
        case Page::Record:   return tr("Grabar", "Record");
        case Page::Video:    return tr("Vídeo", "Video");
        case Page::Audio:    return tr("Audio y mezclador", "Audio and mixer");
        case Page::Overlay:  return tr("Overlay de métricas", "Metrics overlay");
        case Page::Input:    return tr("Teclas, ratón y cursor", "Keys, mouse and pointer");
        case Page::Hotkeys:  return tr("Atajos de teclado", "Keyboard shortcuts");
        case Page::Tools:    return tr("Herramientas", "Tools");
        case Page::Settings: return tr("Ajustes", "Settings");
        case Page::Hardware: return tr("Hardware", "Hardware");
        case Page::Trim:     return tr("Recortar", "Trim");
        default:             return "";
    }
}

} // namespace

void DrawUi() {
    const float s = S();
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("OpenREC", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar);

    // ---- navigation
    const bool recording = g.rec.IsRecording();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * s, 14 * s));
    // Wide enough for the longest page name (big text, longer languages), up to 40 % of the window.
    float navW = 252 * s;
    for (int p = 0; p < static_cast<int>(Page::Count); ++p)
        navW = std::max(navW, ImGui::CalcTextSize(PageTitle(static_cast<Page>(p))).x + 46 * s + 14 * s + 20 * s + 8 * s);
    navW = std::min(navW, std::max(252 * s, io.DisplaySize.x * 0.4f));
    ImGui::BeginChild("nav", ImVec2(navW, 0), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    // Brand: round REC logo + "Open" "REC" (REC in record red).
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10 * s);
    const float logo = fontSubtitle->FontSize * 1.35f;
    Logo(logo, recording, g.rec.IsPaused());
    ImGui::SameLine(0, 10 * s);
    {
        // both words on one baseline, vertically centred on the logo
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float ty = at.y + (logo - fontSubtitle->FontSize) * 0.5f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImGui::PushFont(fontSubtitle);
        const float openW = ImGui::CalcTextSize("Open").x;
        dl->AddText(ImVec2(at.x, ty), Col(T.text), "Open");
        dl->AddText(ImVec2(at.x + openW, ty), Col(ImVec4(0.898f, 0.282f, 0.302f, 1)), "REC");
        ImGui::Dummy(ImVec2(openW + ImGui::CalcTextSize("REC").x, logo));
        ImGui::PopFont();
    }
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10 * s);
    if (recording) {
        ImGui::TextColored(g.rec.IsPaused() ? T.warning : T.danger, "\xE2\x97\x8F %s  %s", g.rec.IsPaused() ? tr("En pausa", "Paused") : tr("Grabando", "Recording"),
                           FormatTime(g.rec.Stats().seconds).c_str());
    } else if (g.countdownActive) {
        ImGui::TextColored(T.danger, ICON_TIMER " %s %d", tr("Empieza en", "Starts in"), static_cast<int>(std::ceil(CountdownLeft())));
    } else {
        ImGui::TextDisabled("%s", Probing() ? tr("Probando codificadores…", "Testing encoders…") : tr("Inactivo", "Idle"));
    }
    ImGui::Dummy(ImVec2(0, 10 * s));
    struct Item { Page page; const char* icon; };
    static const Item items[] = {
        {Page::Record, ICON_RECORD}, {Page::Video, ICON_VIDEO}, {Page::Audio, ICON_MIXER},       {Page::Overlay, ICON_CHART},
        {Page::Input, ICON_MOUSE},   {Page::Hotkeys, ICON_KEYBOARD}, {Page::Trim, ICON_CUT},     {Page::Tools, ICON_TOOLS},
        {Page::Settings, ICON_SETTINGS}, {Page::Hardware, ICON_CHIP},
    };
    for (const auto& it : items)
        if (NavItem(it.icon, PageTitle(it.page), g.page == it.page)) g.page = it.page;
    NavFooter(s);
    ImGui::EndChild();
    ImGui::PopStyleVar();

    // ---- page
    ImGui::SameLine(0, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(32 * s, 22 * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(T.text.x, T.text.y, T.text.z, T.dark ? 0.025f : 0.25f));
    ImGui::BeginChild("page", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    if (g_layoutScrollY >= 0) ImGui::SetScrollY(g_layoutScrollY);   // layout check (diagnostics)
    g_layoutScrollMax = ImGui::GetScrollMaxY();
    g_layoutViewH = ImGui::GetWindowHeight();
    ImGui::PushFont(fontTitle);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(PageTitle(g.page));
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * s));
    g.overlayPageVisible = false;
    switch (g.page) {
        case Page::Record:   PageRecord(); break;
        case Page::Video:    PageVideo(); break;
        case Page::Audio:    PageAudio(); break;
        case Page::Overlay:  PageOverlay(); break;
        case Page::Input:    PageInput(); break;
        case Page::Hotkeys:  PageHotkeys(); break;
        case Page::Tools:    PageTools(); break;
        case Page::Settings: PageSettings(); break;
        case Page::Hardware: PageHardware(); break;
        case Page::Trim:     PageTrim(); break;
        default: break;
    }
    ImGui::Dummy(ImVec2(0, 16 * s));
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    FirstRunDialog();
    ImGui::End();
}
