#include "fluent.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "imgui_internal.h"

namespace fl {

Theme T;
ImFont* fontBody = nullptr;
ImFont* fontSmall = nullptr;
ImFont* fontSubtitle = nullptr;
ImFont* fontTitle = nullptr;
ImFont* fontIconLarge = nullptr;

namespace {

float g_scale = 1.0f;
bool g_openRec = false;

DWORD ReadDword(HKEY root, const wchar_t* path, const wchar_t* name, DWORD def) {
    DWORD v = def, size = sizeof(v);
    if (RegGetValueW(root, path, name, RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS) return def;
    return v;
}

ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

bool FileExists(const char* path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }

// Dear ImGui sizes a font by its full line height (ascender - descender), Windows by its em size:
// "14 px Segoe UI" in Windows is ~18.6 px for ImGui. Reads the font's head / hhea tables to convert.
float EmToImGui(const std::string& file) {
    float factor = 1.33f;   // Segoe UI family, if the file cannot be read
    FILE* f = nullptr;
    if (fopen_s(&f, file.c_str(), "rb") != 0 || !f) return factor;
    auto u16 = [](const unsigned char* p) { return static_cast<unsigned>((p[0] << 8) | p[1]); };
    auto u32 = [](const unsigned char* p) { return (static_cast<unsigned>(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; };
    unsigned char hdr[12];
    unsigned upm = 0;
    int asc = 0, desc = 0;
    if (fread(hdr, 1, 12, f) == 12) {
        long base = 0;
        if (memcmp(hdr, "ttcf", 4) == 0) {   // collection: first font
            unsigned char off[4];
            fseek(f, 12, SEEK_SET);
            if (fread(off, 1, 4, f) == 4) base = static_cast<long>(u32(off));
            fseek(f, base, SEEK_SET);
            fread(hdr, 1, 12, f);
        }
        const unsigned tables = u16(hdr + 4);
        for (unsigned i = 0; i < tables && i < 64; ++i) {
            unsigned char rec[16];
            fseek(f, base + 12 + static_cast<long>(i) * 16, SEEK_SET);
            if (fread(rec, 1, 16, f) != 16) break;
            unsigned char data[8];
            if (memcmp(rec, "head", 4) == 0) {
                fseek(f, static_cast<long>(u32(rec + 8)) + 18, SEEK_SET);
                if (fread(data, 1, 2, f) == 2) upm = u16(data);
            } else if (memcmp(rec, "hhea", 4) == 0) {
                fseek(f, static_cast<long>(u32(rec + 8)) + 4, SEEK_SET);
                if (fread(data, 1, 4, f) == 4) {
                    asc = static_cast<int16_t>(u16(data));
                    desc = static_cast<int16_t>(u16(data + 2));
                }
            }
        }
    }
    fclose(f);
    if (upm > 0 && asc - desc > 0) factor = static_cast<float>(asc - desc) / static_cast<float>(upm);
    return std::clamp(factor, 1.0f, 1.6f);
}

std::string FontPath(const char* file) {
    char win[MAX_PATH];
    GetWindowsDirectoryA(win, MAX_PATH);
    return std::string(win) + "\\Fonts\\" + file;
}

} // namespace

ImU32 Col(const ImVec4& c, float alphaMul) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alphaMul)); }
float Scale() { return g_scale; }
bool OpenRecSkin() { return g_openRec; }

void LoadSystemTheme(bool openRecSkin) {
    g_openRec = openRecSkin;
    if (openRecSkin) {
        // Graphite + record red. Always dark; the window keeps a Mica backdrop tinted gray.
        T.dark = true;
        T.accent = ImVec4(0.898f, 0.282f, 0.302f, 1);          // #E5484D
        T.accentHover = ImVec4(0.945f, 0.365f, 0.380f, 1);
        T.accentActive = ImVec4(0.780f, 0.220f, 0.240f, 1);
        T.accentText = ImVec4(1, 1, 1, 1);
        T.text = ImVec4(0.953f, 0.953f, 0.961f, 1);
        // Secondary text stays readable on graphite/Mica: ~7:1 and ~4.5:1 contrast.
        T.textDim = ImVec4(0.953f, 0.953f, 0.961f, 0.80f);
        T.textFaint = ImVec4(0.953f, 0.953f, 0.961f, 0.60f);
        T.card = ImVec4(0.62f, 0.63f, 0.66f, 0.075f);
        T.cardBorder = ImVec4(0, 0, 0, 0.28f);
        T.control = ImVec4(0.70f, 0.71f, 0.74f, 0.085f);
        T.controlHover = ImVec4(0.70f, 0.71f, 0.74f, 0.13f);
        T.controlActive = ImVec4(0.70f, 0.71f, 0.74f, 0.06f);
        T.stroke = ImVec4(1, 1, 1, 0.085f);
        T.solidBg = ImVec4(0.118f, 0.118f, 0.128f, 1);
        T.danger = ImVec4(1.00f, 0.42f, 0.40f, 1);
        T.success = ImVec4(0.42f, 0.80f, 0.45f, 1);
        T.warning = ImVec4(0.99f, 0.78f, 0.30f, 1);
        return;
    }
    T.dark = ReadDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                       L"AppsUseLightTheme", 0) == 0;
    // AccentColor is ABGR.
    const DWORD abgr = ReadDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFD47800);
    ImVec4 base((abgr & 0xFF) / 255.0f, ((abgr >> 8) & 0xFF) / 255.0f, ((abgr >> 16) & 0xFF) / 255.0f, 1.0f);
    const ImVec4 white(1, 1, 1, 1), black(0, 0, 0, 1);
    if (T.dark) {
        // Dark theme uses a light tint of the accent with dark text (like Windows 11 buttons).
        T.accent = Mix(base, white, 0.45f);
        T.accentHover = Mix(T.accent, black, 0.08f);
        T.accentActive = Mix(T.accent, black, 0.18f);
        T.accentText = ImVec4(0, 0, 0, 0.92f);
        T.text = ImVec4(1, 1, 1, 1);
        T.textDim = ImVec4(1, 1, 1, 0.80f);
        T.textFaint = ImVec4(1, 1, 1, 0.60f);
        T.card = ImVec4(1, 1, 1, 0.050f);
        T.cardBorder = ImVec4(0, 0, 0, 0.20f);
        T.control = ImVec4(1, 1, 1, 0.060f);
        T.controlHover = ImVec4(1, 1, 1, 0.090f);
        T.controlActive = ImVec4(1, 1, 1, 0.040f);
        T.stroke = ImVec4(1, 1, 1, 0.090f);
        T.solidBg = ImVec4(0.125f, 0.125f, 0.125f, 1);
        T.danger = ImVec4(1.00f, 0.42f, 0.40f, 1);
        T.success = ImVec4(0.42f, 0.80f, 0.45f, 1);
        T.warning = ImVec4(0.99f, 0.78f, 0.30f, 1);
    } else {
        T.accent = Mix(base, black, 0.15f);
        T.accentHover = Mix(T.accent, white, 0.10f);
        T.accentActive = Mix(T.accent, white, 0.20f);
        T.accentText = ImVec4(1, 1, 1, 1);
        T.text = ImVec4(0, 0, 0, 0.90f);
        T.textDim = ImVec4(0, 0, 0, 0.74f);
        T.textFaint = ImVec4(0, 0, 0, 0.58f);
        T.card = ImVec4(1, 1, 1, 0.70f);
        T.cardBorder = ImVec4(0, 0, 0, 0.07f);
        T.control = ImVec4(1, 1, 1, 0.75f);
        T.controlHover = ImVec4(0.98f, 0.98f, 0.98f, 0.60f);
        T.controlActive = ImVec4(0.96f, 0.96f, 0.96f, 0.40f);
        T.stroke = ImVec4(0, 0, 0, 0.10f);
        T.solidBg = ImVec4(0.953f, 0.953f, 0.953f, 1);
        T.danger = ImVec4(0.77f, 0.17f, 0.11f, 1);
        T.success = ImVec4(0.06f, 0.48f, 0.06f, 1);
        T.warning = ImVec4(0.62f, 0.37f, 0.00f, 1);
    }
}

void Setup(float dpi, bool mica, float fontScale) {
    g_scale = dpi;
    const float fs = std::clamp(fontScale, 0.7f, 1.6f);
    T.mica = mica;
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    static const ImWchar textRanges[] = {0x0020, 0x017F, 0x2010, 0x205E, 0x2190, 0x2193, 0x2212, 0x2212, 0x2248, 0x2248, 0x25CF, 0x25CF, 0};
    static const ImWchar iconRanges[] = {0xE700, 0xE7FF, 0xE800, 0xE8FF, 0xE900, 0xE9FF, 0xEA18, 0xEA18, 0xED1A, 0xED1A, 0};
    const std::string var = FontPath("SegUIVar.ttf");
    const std::string ui = FileExists(var.c_str()) ? var : FontPath("segoeui.ttf");
    const std::string semibold = FileExists(FontPath("seguisb.ttf").c_str()) ? FontPath("seguisb.ttf") : ui;
    std::string icons = FontPath("SegoeIcons.ttf");
    if (!FileExists(icons.c_str())) icons = FontPath("segmdl2.ttf");
    const bool haveUi = FileExists(ui.c_str()), haveIcons = FileExists(icons.c_str());

    // Sizes below are Windows em sizes (Fluent type ramp: body 14, caption 12, subtitle 20, title 28)
    // at the monitor's scale, converted to what Dear ImGui expects and rounded to whole pixels so text
    // stays sharp.
    const float textEm = haveUi ? EmToImGui(ui) : 1.0f;
    const float iconEm = haveIcons ? EmToImGui(icons) : 1.0f;
    auto add = [&](const std::string& file, float px, bool withIcons) -> ImFont* {
        ImFont* f = nullptr;
        ImFontConfig cfg;
        cfg.OversampleH = 3;
        cfg.OversampleV = 1;
        cfg.PixelSnapH = true;
        const float size = std::round(px * dpi * textEm);
        if (haveUi) f = io.Fonts->AddFontFromFileTTF(file.c_str(), size, &cfg, textRanges);
        if (!f) {
            ImFontConfig def;
            def.SizePixels = std::round(px * dpi * 1.25f);
            f = io.Fonts->AddFontDefault(&def);
        }
        if (withIcons && haveIcons) {
            ImFontConfig ic;
            ic.MergeMode = true;
            ic.PixelSnapH = true;
            const float isz = std::round(px * dpi * 1.05f * iconEm);
            // centre the icon on the text's x-height
            ic.GlyphOffset = ImVec2(0, std::round((size - isz) * 0.5f + px * dpi * 0.12f));
            ic.GlyphMinAdvanceX = std::round(px * dpi * 1.15f);
            io.Fonts->AddFontFromFileTTF(icons.c_str(), isz, &ic, iconRanges);
        }
        return f;
    };
    fontBody = add(ui, 14.0f * fs, true);
    fontSmall = add(ui, 12.0f * fs, true);
    fontSubtitle = add(semibold, 20.0f * fs, true);
    fontTitle = add(semibold, 28.0f * fs, false);
    if (haveIcons) {
        ImFontConfig ic;
        fontIconLarge = io.Fonts->AddFontFromFileTTF(icons.c_str(), std::round(20.0f * dpi * iconEm), &ic, iconRanges);
    }
    if (!fontIconLarge) fontIconLarge = fontSubtitle;
    io.FontDefault = fontBody;

    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle();
    st.WindowPadding = ImVec2(0, 0);
    st.FramePadding = ImVec2(11, 7);
    st.ItemSpacing = ImVec2(10, 10);
    st.ItemInnerSpacing = ImVec2(8, 6);
    st.CellPadding = ImVec2(6, 6);
    st.WindowRounding = 8;
    st.ChildRounding = 6;
    st.FrameRounding = 4;
    st.PopupRounding = 8;
    st.ScrollbarRounding = 6;
    st.GrabRounding = 3;
    st.TabRounding = 4;
    st.ScrollbarSize = 10;
    st.GrabMinSize = 8;
    st.WindowBorderSize = 0;
    st.ChildBorderSize = 1;
    st.PopupBorderSize = 1;
    st.FrameBorderSize = 1;
    st.SeparatorTextBorderSize = 1;
    st.ScaleAllSizes(dpi);

    ImVec4* c = st.Colors;
    const ImVec4 clear(0, 0, 0, 0);
    c[ImGuiCol_Text] = T.text;
    c[ImGuiCol_TextDisabled] = T.textDim;
    c[ImGuiCol_WindowBg] = mica ? clear : T.solidBg;
    c[ImGuiCol_ChildBg] = clear;
    c[ImGuiCol_PopupBg] = T.dark ? ImVec4(0.17f, 0.17f, 0.17f, 0.99f) : ImVec4(0.98f, 0.98f, 0.98f, 0.99f);
    c[ImGuiCol_Border] = T.stroke;
    c[ImGuiCol_BorderShadow] = clear;
    c[ImGuiCol_FrameBg] = T.control;
    c[ImGuiCol_FrameBgHovered] = T.controlHover;
    c[ImGuiCol_FrameBgActive] = T.controlActive;
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = c[ImGuiCol_PopupBg];
    c[ImGuiCol_MenuBarBg] = clear;
    c[ImGuiCol_ScrollbarBg] = clear;
    auto alpha = [](ImVec4 v, float a) { v.w = a; return v; };   // scrollbar stays subtle
    c[ImGuiCol_ScrollbarGrab] = alpha(T.text, 0.30f);
    c[ImGuiCol_ScrollbarGrabHovered] = alpha(T.text, 0.50f);
    c[ImGuiCol_ScrollbarGrabActive] = alpha(T.text, 0.60f);
    c[ImGuiCol_CheckMark] = T.accentText;
    // Darker, narrower grab so the value printed on the slider stays readable.
    c[ImGuiCol_SliderGrab] = ImVec4(T.accent.x * 0.62f, T.accent.y * 0.62f, T.accent.z * 0.62f, 1.0f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(T.accent.x * 0.75f, T.accent.y * 0.75f, T.accent.z * 0.75f, 1.0f);
    c[ImGuiCol_Button] = T.control;
    c[ImGuiCol_ButtonHovered] = T.controlHover;
    c[ImGuiCol_ButtonActive] = T.controlActive;
    c[ImGuiCol_Header] = ImVec4(T.text.x, T.text.y, T.text.z, 0.06f);
    c[ImGuiCol_HeaderHovered] = ImVec4(T.text.x, T.text.y, T.text.z, 0.08f);
    c[ImGuiCol_HeaderActive] = ImVec4(T.text.x, T.text.y, T.text.z, 0.05f);
    c[ImGuiCol_Separator] = T.stroke;
    c[ImGuiCol_SeparatorHovered] = T.accent;
    c[ImGuiCol_SeparatorActive] = T.accent;
    c[ImGuiCol_ResizeGrip] = clear;
    c[ImGuiCol_ResizeGripHovered] = clear;
    c[ImGuiCol_ResizeGripActive] = clear;
    c[ImGuiCol_TableHeaderBg] = clear;
    c[ImGuiCol_TableBorderStrong] = T.stroke;
    c[ImGuiCol_TableBorderLight] = T.stroke;
    c[ImGuiCol_TableRowBg] = clear;
    c[ImGuiCol_TableRowBgAlt] = ImVec4(T.text.x, T.text.y, T.text.z, 0.03f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(T.accent.x, T.accent.y, T.accent.z, 0.35f);
    c[ImGuiCol_NavHighlight] = T.accent;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.35f);
    c[ImGuiCol_PlotHistogram] = T.accent;
    c[ImGuiCol_PlotLines] = T.accent;
}

void Section(const char* text) {
    ImGui::Dummy(ImVec2(0, 10 * g_scale));
    ImGui::PushFont(fontBody);
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
}

void BeginCard(const char* id) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, T.card);
    ImGui::PushStyleColor(ImGuiCol_Border, T.cardBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20 * g_scale, 16 * g_scale));
    ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PushTextWrapPos(0.0f);   // plain text wraps at the card's edge instead of running under it
}

void EndCard() {
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    ImGui::Dummy(ImVec2(0, 2 * g_scale));
}

namespace {
struct RowState {
    float startY = 0, height = 0;
    float controlX = 0, controlW = 0;   // the control column, window coordinates
};
RowState g_row;
}

float RowControlWidth() { return g_row.controlW; }

void ControlNote(const ImVec4& color, const char* text) {
    ImGui::PushTextWrapPos(g_row.controlX + g_row.controlW);
    ImGui::PushFont(fontSmall);
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
    ImGui::PopTextWrapPos();
}

void BeginRow(const char* icon, const char* title, const char* desc, float controlWidth) {
    const float s = g_scale;
    const float x0 = ImGui::GetCursorPosX();
    const float avail = ImGui::GetContentRegionAvail().x;
    const float lineH = ImGui::GetTextLineHeight();
    const float smallH = fontSmall->FontSize;
    const float textH = lineH + (desc && *desc ? smallH + 2 * s : 0);
    const float rowH = std::max(textH, ImGui::GetFrameHeight()) + 12 * s;
    g_row.startY = ImGui::GetCursorPosY();
    g_row.height = rowH;
    float tx = x0;
    if (icon && *icon) {
        ImGui::SetCursorPos(ImVec2(x0, g_row.startY + (rowH - lineH) * 0.5f));
        ImGui::TextUnformatted(icon);
        tx = x0 + 30 * s;
    }
    // A control too wide to leave the text a fair share of the row goes under the text instead.
    if (controlWidth > avail * 0.58f) {
        const float textW = avail - (tx - x0);
        ImGui::SetCursorPos(ImVec2(tx, g_row.startY + 6 * s));
        ImGui::PushTextWrapPos(tx + textW);
        ImGui::TextUnformatted(title);
        if (desc && *desc) {
            ImGui::SetCursorPos(ImVec2(tx, ImGui::GetCursorPosY() - 2 * s));
            ImGui::PushFont(fontSmall);
            ImGui::PushStyleColor(ImGuiCol_Text, T.textDim);
            ImGui::TextUnformatted(desc);
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
        ImGui::PopTextWrapPos();
        g_row.controlX = tx;
        g_row.controlW = std::min(controlWidth, textW);
        ImGui::SetCursorPos(ImVec2(tx, ImGui::GetCursorPosY() + 4 * s));
        g_row.height = 0;
        ImGui::SetNextItemWidth(g_row.controlW);
        ImGui::BeginGroup();
        return;
    }
    const float leftW = avail - controlWidth - (tx - x0) - 12 * s;
    ImGui::SetCursorPos(ImVec2(tx, g_row.startY + (rowH - textH) * 0.5f));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + leftW);
    ImGui::TextUnformatted(title);
    if (desc && *desc) {
        ImGui::SetCursorPos(ImVec2(tx, ImGui::GetCursorPosY() - 4 * s + 2 * s));
        ImGui::PushFont(fontSmall);
        ImGui::PushStyleColor(ImGuiCol_Text, T.textDim);
        ImGui::TextUnformatted(desc);
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }
    ImGui::PopTextWrapPos();
    // A wrapped description may be taller than planned.
    g_row.height = std::max(g_row.height, ImGui::GetCursorPosY() - g_row.startY + 4 * s);
    g_row.controlX = x0 + avail - controlWidth;
    g_row.controlW = controlWidth;
    ImGui::SetCursorPos(ImVec2(g_row.controlX, g_row.startY + (g_row.height - ImGui::GetFrameHeight()) * 0.5f));
    ImGui::SetNextItemWidth(controlWidth);
    ImGui::BeginGroup();
}

void EndRow() {
    ImGui::EndGroup();
    const float endY = std::max(ImGui::GetCursorPosY(), g_row.startY + g_row.height);
    ImGui::SetCursorPosY(endY);
    ImGui::Dummy(ImVec2(0, 0));
}

void RowSeparator() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    dl->AddLine(ImVec2(p.x, p.y), ImVec2(p.x + w, p.y), Col(T.stroke));
    ImGui::Dummy(ImVec2(0, 4 * g_scale));
}

bool Toggle(const char* id, bool* v) {
    const float s = g_scale;
    const ImVec2 size(40 * s, 20 * s);
    ImVec2 p = ImGui::GetCursorScreenPos();
    // align to frame height
    p.y += (ImGui::GetFrameHeight() - size.y) * 0.5f;
    ImGui::SetCursorScreenPos(p);
    const bool clicked = ImGui::InvisibleButton(id, size);
    if (clicked) *v = !*v;
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = size.y * 0.5f;
    const ImVec2 b(p.x + size.x, p.y + size.y);
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    const float a = disabled ? 0.4f : 1.0f;
    if (*v) {
        dl->AddRectFilled(p, b, Col(hovered ? T.accentHover : T.accent, a), r);
        const float kr = (hovered ? 7.0f : 6.0f) * s;
        dl->AddCircleFilled(ImVec2(b.x - r, p.y + r), kr, Col(T.accentText, a));
    } else {
        dl->AddRectFilled(p, b, Col(hovered ? T.controlHover : T.control, a), r);
        dl->AddRect(p, b, Col(T.textDim, a), r, 0, 1.0f * s);
        const float kr = (hovered ? 6.0f : 5.0f) * s;
        dl->AddCircleFilled(ImVec2(p.x + r, p.y + r), kr, Col(T.textDim, a));
    }
    return clicked;
}

bool Check(const char* label, bool* v) {
    const float s = g_scale;
    const float box = std::round(18 * s);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float lineH = ImGui::GetFrameHeight();
    const ImVec2 textSize = ImGui::CalcTextSize(label, nullptr, true);
    ImGui::PushID(label);
    const bool clicked = ImGui::InvisibleButton("##chk", ImVec2(box + 10 * s + textSize.x, lineH));
    ImGui::PopID();
    if (clicked) *v = !*v;
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a(p.x, p.y + (lineH - box) * 0.5f), b(a.x + box, a.y + box);
    const float r = 4 * s;
    if (*v) {
        dl->AddRectFilled(a, b, Col(hovered ? T.accentHover : T.accent), r);
        // small, thin check mark (about half the box), like Windows 11
        const ImVec2 pts[3] = {ImVec2(a.x + box * 0.28f, a.y + box * 0.52f), ImVec2(a.x + box * 0.44f, a.y + box * 0.67f),
                               ImVec2(a.x + box * 0.73f, a.y + box * 0.36f)};
        dl->AddPolyline(pts, 3, Col(T.accentText), ImDrawFlags_None, std::max(1.0f, 1.6f * s));
    } else {
        dl->AddRectFilled(a, b, Col(hovered ? T.controlHover : T.control), r);
        dl->AddRect(a, b, Col(T.textDim), r, 0, std::max(1.0f, 1.0f * s));
    }
    dl->AddText(ImVec2(b.x + 10 * s, p.y + (lineH - ImGui::GetTextLineHeight()) * 0.5f), Col(T.text), label,
                ImGui::FindRenderedTextEnd(label));
    return clicked;
}

bool AccentButton(const char* label, const ImVec2& size) {
    ImGui::PushStyleColor(ImGuiCol_Button, T.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, T.accentHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, T.accentActive);
    ImGui::PushStyleColor(ImGuiCol_Text, T.accentText);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    const bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return r;
}

bool SubtleButton(const char* label, const ImVec2& size) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    const bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(2);
    return r;
}

bool Segmented(const char* id, int* value, const char* const* items, int count, float width) {
    ImGui::PushID(id);
    const float s = g_scale;
    const float avail = ImGui::GetContentRegionAvail().x;
    const float total = width > 0 ? std::min(width, avail) : avail;
    // As many segments per line as their labels allow (all of them when they fit, else several lines).
    float widest = 0;
    for (int i = 0; i < count; ++i) widest = std::max(widest, ImGui::CalcTextSize(items[i], nullptr, true).x);
    const float need = widest + ImGui::GetStyle().FramePadding.x * 2 + 4 * s;
    const int perLine = std::clamp(static_cast<int>((total + 2 * s) / (need + 2 * s)), 1, count);
    const int lines = (count + perLine - 1) / perLine;
    const int cols = (count + lines - 1) / lines;   // balanced lines
    const float w = (total - (cols - 1) * 2 * s) / cols;
    bool changed = false;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2 * s, 2 * s));
    for (int i = 0; i < count; ++i) {
        if (i % cols) ImGui::SameLine();
        const bool sel = *value == i;
        if (sel ? AccentButton(items[i], ImVec2(w, 0)) : ImGui::Button(items[i], ImVec2(w, 0))) {
            if (*value != i) changed = true;
            *value = i;
        }
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return changed;
}

bool NavItem(const char* icon, const char* label, bool selected) {
    const float s = g_scale;
    const float w = ImGui::GetContentRegionAvail().x, h = 36 * s;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    const bool clicked = ImGui::InvisibleButton("nav", ImVec2(w, h));
    ImGui::PopID();
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (selected || hovered)
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h),
                          Col(ImVec4(T.text.x, T.text.y, T.text.z, selected ? 0.07f : 0.045f)), 5 * s);
    if (selected)
        dl->AddRectFilled(ImVec2(p.x, p.y + h * 0.3f), ImVec2(p.x + 3 * s, p.y + h * 0.7f), Col(T.accent), 2 * s);
    const float ty = p.y + (h - ImGui::GetTextLineHeight()) * 0.5f;
    dl->AddText(ImVec2(p.x + 14 * s, ty), Col(T.text), icon);
    const ImVec2 lp(p.x + 46 * s, ty);
    if (ImGui::CalcTextSize(label).x > p.x + w - 8 * s - lp.x) {   // still too long: cut with "…", full name in the tooltip
        ImGui::PushStyleColor(ImGuiCol_Text, T.text);
        ImGui::RenderTextEllipsis(dl, lp, ImVec2(p.x + w - 8 * s, p.y + h), p.x + w - 8 * s, p.x + w - 8 * s, label, nullptr, nullptr);
        ImGui::PopStyleColor();
        if (hovered) ImGui::SetTooltip("%s", label);
    } else {
        dl->AddText(lp, Col(T.text), label);
    }
    return clicked;
}

void VuMeter(const char* id, const float* levels, int channels, const ImVec2& size, const char* const* labels) {
    const float s = g_scale;
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float labelH = labels ? fontSmall->FontSize + 2 * s : 0;
    const float barH = size.y - labelH;
    const float gap = 2 * s;
    const float bw = std::max(2.0f, (size.x - gap * (channels - 1)) / std::max(1, channels));
    auto yFor = [&](float db) { return p.y + barH * (1.0f - (std::clamp(db, -60.0f, 0.0f) + 60.0f) / 60.0f); };
    const ImU32 green = IM_COL32(64, 200, 96, 255), yellow = IM_COL32(240, 200, 50, 255), red = IM_COL32(240, 70, 60, 255);
    for (int c = 0; c < channels; ++c) {
        const float x0 = p.x + c * (bw + gap), x1 = x0 + bw;
        dl->AddRectFilled(ImVec2(x0, p.y), ImVec2(x1, p.y + barH), Col(T.control, 1.6f), 2 * s);
        const float lv = levels[c];
        const float db = lv > 1e-6f ? 20.0f * std::log10(lv) : -100.0f;
        if (db > -60) {
            const float yTop = yFor(db);
            // segments: <-12 green, -12..-3 yellow, >-3 red
            const float yG = yFor(-12), yY = yFor(-3);
            dl->AddRectFilled(ImVec2(x0, std::max(yTop, yG)), ImVec2(x1, p.y + barH), green);
            if (yTop < yG) dl->AddRectFilled(ImVec2(x0, std::max(yTop, yY)), ImVec2(x1, yG), yellow);
            if (yTop < yY) dl->AddRectFilled(ImVec2(x0, yTop), ImVec2(x1, yY), red);
        }
        if (labels && labels[c]) {
            ImGui::PushFont(fontSmall);
            const ImVec2 ts = ImGui::CalcTextSize(labels[c]);
            dl->AddText(ImVec2(x0 + (bw - ts.x) * 0.5f, p.y + barH + 1 * s), Col(T.textDim), labels[c]);
            ImGui::PopFont();
        }
    }
    // dB ticks
    for (float t : {-6.0f, -12.0f, -24.0f, -48.0f}) {
        const float y = yFor(t);
        dl->AddLine(ImVec2(p.x - 2 * s, y), ImVec2(p.x, y), Col(T.textFaint));
    }
    if (ImGui::IsMouseHoveringRect(p, ImVec2(p.x + size.x, p.y + size.y))) {
        ImGui::BeginTooltip();
        for (int c = 0; c < channels; ++c) {
            const float db = levels[c] > 1e-6f ? 20.0f * std::log10(levels[c]) : -100.0f;
            ImGui::Text("%s  %s", labels && labels[c] ? labels[c] : "", db > -100 ? (std::to_string((int)std::round(db)) + " dB").c_str() : "-inf");
        }
        ImGui::EndTooltip();
    }
    ImGui::PopID();
}

void Logo(float size, bool recording, bool paused) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size, size));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    const float r = size * 0.5f;
    dl->AddCircleFilled(c, r, IM_COL32(44, 45, 49, 255), 48);
    dl->AddCircle(c, r * 0.80f, IM_COL32(205, 207, 214, 235), 48, std::max(1.0f, size * 0.075f));
    const ImU32 dot = paused ? IM_COL32(250, 184, 38, 255) : IM_COL32(229, 72, 77, 255);
    float dr = r * 0.44f;
    if (recording && !paused) dr *= 0.92f + 0.08f * std::sin(static_cast<float>(ImGui::GetTime()) * 5.0f);
    dl->AddCircleFilled(c, dr, dot, 40);
}

void HelpMarker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled(ICON_INFO);
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

} // namespace fl
