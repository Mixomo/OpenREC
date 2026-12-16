// Layout check (diagnostics, OPENREC_LAYOUT_CHECK=<folder>): walks every page at several interface
// scales, text sizes and window sizes, scrolling through each page, and reports every piece of text cut
// off by the edge of its card, child area or the scrollbar. Text is found in the draw data: glyph quads
// (textured from the font atlas, not its white pixel) that reach past the clip rectangle they are drawn
// in. Each finding goes to <folder>\layout.txt with the page, scale, text size and position, plus a
// screenshot with the cut text framed in red.
#include "layout_check.h"

#include "imgui.h"   // before app.h, whose global `g` its inline helpers would shadow

#include "app.h"
#include "screenshot.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

extern float g_layoutScrollY;     // ui.cpp: page scroll requested by the check (< 0: none)
extern float g_layoutScrollMax;   // ui.cpp: the page's maximum scroll, last frame
extern float g_layoutViewH;       // ui.cpp: visible height of the page

namespace {

struct Combo { uint32_t scale, font; int w, h; };
const Combo kCombos[] = {
    {100, 100, 1600, 1000}, {75, 80, 1280, 800}, {100, 150, 1280, 800}, {150, 100, 1600, 1000},
    {150, 150, 1600, 1000}, {200, 100, 1900, 1200}, {200, 150, 1900, 1200}, {125, 120, 1366, 860},
};

struct State {
    bool active = false;
    uint32_t scale0 = 100, font0 = 100;   // restored at the end
    std::wstring dir;
    size_t combo = 0;
    int page = 0;
    int wait = 0;          // frames to let a change settle
    float scroll = 0;
    int stage = 0;         // 0 apply combo, 1 page start, 2 scrolling
    int findings = 0, shots = 0;
    std::string pending;   // findings of this frame (logged with a screenshot)
    std::vector<ImVec4> boxes;
} st;

void Log(const std::string& line) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, (st.dir + L"\\layout.txt").c_str(), L"ab") == 0 && f) {
        fwrite(line.data(), 1, line.size(), f);
        fclose(f);
    }
}

// Codepoint of a glyph quad, from its atlas position (every font shares the atlas).
unsigned GlyphCodepoint(const ImVec2& uv) {
    for (ImFont* f : ImGui::GetIO().Fonts->Fonts)
        for (const ImFontGlyph& gl : f->Glyphs)
            if (std::abs(gl.U0 - uv.x) < 1e-6f && std::abs(gl.V0 - uv.y) < 1e-6f) return gl.Codepoint;
    return '?';
}

void AppendUtf8(std::string& out, unsigned c) {
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) { out += static_cast<char>(0xC0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 63)); }
    else { out += static_cast<char>(0xE0 | (c >> 12)); out += static_cast<char>(0x80 | ((c >> 6) & 63)); out += static_cast<char>(0x80 | (c & 63)); }
}

uint64_t UvKey(const ImVec2& uv) {
    uint32_t a, b;
    memcpy(&a, &uv.x, 4);
    memcpy(&b, &uv.y, 4);
    return (static_cast<uint64_t>(a) << 32) | b;
}

struct Quad { float x0, y0, x1, y1; ImVec2 uv, uv1; };

// Glyph quads past their clip rectangle; each cut line is logged with the text drawn on it.
void Scan(const ImDrawData* dd) {
    const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
    const ImTextureID fontTex = ImGui::GetIO().Fonts->TexID;
    std::unordered_map<uint64_t, float> glyphU1;   // atlas position -> right edge of each glyph
    for (ImFont* f : ImGui::GetIO().Fonts->Fonts)
        for (const ImFontGlyph& gl : f->Glyphs) glyphU1[UvKey(ImVec2(gl.U0, gl.V0))] = gl.U1;
    for (int l = 0; l < dd->CmdListsCount; ++l) {
        const ImDrawList* list = dd->CmdLists[l];
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback || cmd.GetTexID() != fontTex) continue;
            const ImVec4 c = cmd.ClipRect;
            std::vector<Quad> quads;
            for (unsigned i = 0; i + 5 < cmd.ElemCount; i += 6) {   // glyphs are quads: 6 indices over 4 vertices
                const ImDrawVert& a = list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + i]];
                const ImDrawVert& b = list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + i + 2]];
                if ((a.uv.x == white.x && a.uv.y == white.y) || a.uv.x == b.uv.x || a.uv.y == b.uv.y) continue;
                quads.push_back({std::min(a.pos.x, b.pos.x), std::min(a.pos.y, b.pos.y), std::max(a.pos.x, b.pos.x),
                                 std::max(a.pos.y, b.pos.y), ImVec2(std::min(a.uv.x, b.uv.x), std::min(a.uv.y, b.uv.y)),
                                 ImVec2(std::max(a.uv.x, b.uv.x), std::max(a.uv.y, b.uv.y))});
            }
            for (const Quad& q : quads) {
                if (q.y1 <= c.y || q.y0 >= c.w) continue;                 // scrolled out vertically: fine
                // Labels clipped on the CPU (buttons, combos) keep their quad inside but lose part of the glyph:
                // its texture coordinates end before the glyph's own.
                bool trimmed = false;
                if (auto it = glyphU1.find(UvKey(q.uv)); it != glyphU1.end()) trimmed = q.uv1.x < it->second - 1e-6f;
                if (!trimmed && q.x1 <= c.z + 1.0f && q.x0 >= c.x - 1.0f) continue;   // inside
                if (q.y0 < c.y - 1.0f || q.y1 > c.w + 1.0f) continue;     // only horizontal cuts
                const float cy = (q.y0 + q.y1) * 0.5f;
                bool seen = false;
                for (auto& bx : st.boxes)
                    if (cy > bx.y && cy < bx.w && std::abs(bx.x - q.x0) < 4000) {
                        if (q.x0 < bx.z + 40 && q.x1 > bx.x - 40) { bx.x = std::min(bx.x, q.x0); bx.z = std::max(bx.z, q.x1); seen = true; }
                    }
                if (seen) continue;
                // the whole line this glyph is on
                std::vector<const Quad*> line;
                for (const Quad& o : quads)
                    if (o.y0 < cy && o.y1 > cy) line.push_back(&o);
                std::sort(line.begin(), line.end(), [](const Quad* x, const Quad* y) { return x->x0 < y->x0; });
                std::string text;
                float lastX = -1e9f, y0 = q.y0, y1 = q.y1;
                for (const Quad* o : line) {
                    if (o->x0 - lastX > (o->y1 - o->y0) * 0.25f && !text.empty()) text += ' ';
                    AppendUtf8(text, GlyphCodepoint(o->uv));
                    lastX = o->x1;
                    y0 = std::min(y0, o->y0);
                    y1 = std::max(y1, o->y1);
                }
                st.boxes.push_back(ImVec4(q.x0, y0, q.x1, y1));
                char head[160];
                snprintf(head, sizeof(head), "  cut at x=%.0f y=%.0f (clip x %.0f..%.0f): ", q.x0, q.y0, c.x, c.z);
                st.pending += head + text.substr(text.size() > 160 ? text.size() - 160 : 0) + "\n";
            }
        }
    }
}

void SaveShot(ID3D11DeviceContext* ctx, ID3D11Texture2D* back, const std::wstring& path) {
    D3D11_TEXTURE2D_DESC td{};
    back->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ComPtr<ID3D11Device> dev;
    back->GetDevice(&dev);
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) return;
    ctx->CopyResource(staging.Get(), back);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
    FrameImage img;
    img.width = td.Width;
    img.height = td.Height;
    img.pixels.resize(static_cast<size_t>(td.Width) * td.Height * 4);
    for (UINT y = 0; y < td.Height; ++y)
        memcpy(img.pixels.data() + static_cast<size_t>(y) * td.Width * 4, static_cast<uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch,
               td.Width * 4);
    ctx->Unmap(staging.Get(), 0);
    auto px = [&](int x, int y) -> uint8_t* {
        x = std::clamp(x, 0, static_cast<int>(td.Width) - 1);
        y = std::clamp(y, 0, static_cast<int>(td.Height) - 1);
        return img.pixels.data() + (static_cast<size_t>(y) * td.Width + x) * 4;
    };
    for (size_t i = 0; i < img.pixels.size(); i += 4) img.pixels[i + 3] = 255;   // premultiplied, over Mica: opaque
    for (const auto& b : st.boxes)   // red frame around the cut text
        for (int k = 0; k < 2; ++k) {
            for (int x = static_cast<int>(b.x) - 3; x <= static_cast<int>(b.z) + 3; ++x) {
                uint8_t* p1 = px(x, static_cast<int>(b.y) - 3 - k);
                uint8_t* p2 = px(x, static_cast<int>(b.w) + 3 + k);
                p1[0] = p2[0] = 0; p1[1] = p2[1] = 0; p1[2] = p2[2] = 255;
            }
            for (int y = static_cast<int>(b.y) - 3; y <= static_cast<int>(b.w) + 3; ++y) {
                uint8_t* p1 = px(static_cast<int>(b.x) - 3 - k, y);
                uint8_t* p2 = px(static_cast<int>(b.z) + 3 + k, y);
                p1[0] = p2[0] = 0; p1[1] = p2[1] = 0; p1[2] = p2[2] = 255;
            }
        }
    std::wstring err;
    SaveFrameImage(img, path, true, err);
}

} // namespace

bool LayoutCheckActive() { return st.active; }

void LayoutCheckInit() {
    wchar_t dir[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"OPENREC_LAYOUT_CHECK", dir, MAX_PATH) || !dir[0]) return;
    st.active = true;
    st.dir = dir;
    st.scale0 = g.s.uiScale;
    st.font0 = g.s.uiFontSize;
    DeleteFileW((st.dir + L"\\layout.txt").c_str());
}

void LayoutCheckBeforeFrame() {
    if (!st.active) return;
    if (st.wait > 0) { --st.wait; return; }
    if (st.stage == 0) {
        if (st.combo >= sizeof(kCombos) / sizeof(kCombos[0])) {
            char line[96];
            snprintf(line, sizeof(line), "done: %d findings\n", st.findings);
            Log(line);
            st.active = false;
            g_layoutScrollY = -1;
            g.s.uiScale = st.scale0;
            g.s.uiFontSize = st.font0;
            DestroyWindow(g.hwnd);
            return;
        }
        const Combo& c = kCombos[st.combo];
        g.s.uiScale = c.scale;
        g.s.uiFontSize = c.font;
        RequestUiRebuild();
        SetWindowPos(g.hwnd, nullptr, 20, 20, c.w, c.h, SWP_NOZORDER | SWP_NOACTIVATE);
        st.page = 0;
        st.stage = 1;
        st.wait = 6;
        return;
    }
    if (st.stage == 1) {
        g.page = static_cast<Page>(st.page);
        st.scroll = 0;
        g_layoutScrollY = 0;
        st.stage = 2;
        st.wait = 4;
        return;
    }
}

void LayoutCheckAfterRender(ID3D11DeviceContext* ctx, ID3D11Texture2D* back) {
    if (!st.active || st.wait > 0 || st.stage != 2) return;
    st.boxes.clear();
    st.pending.clear();
    Scan(ImGui::GetDrawData());
    const Combo& c = kCombos[st.combo];
    if (!st.pending.empty()) {
        ++st.findings;
        wchar_t name[96];
        swprintf_s(name, L"\\cut_%03d.png", st.shots++);
        char head[200];
        snprintf(head, sizeof(head), "page=%d scale=%u font=%u window=%dx%d scroll=%.0f -> %ls\n", st.page, c.scale, c.font, c.w, c.h,
                 st.scroll, name + 1);
        Log(head + st.pending);
        SaveShot(ctx, back, st.dir + name);
    }
    // next scroll position, next page, next combination
    if (st.scroll < g_layoutScrollMax - 1) {
        st.scroll = std::min(g_layoutScrollMax, st.scroll + std::max(100.0f, g_layoutViewH * 0.7f));
        g_layoutScrollY = st.scroll;
        st.wait = 2;
    } else if (++st.page < static_cast<int>(Page::Count)) {
        st.stage = 1;
    } else {
        ++st.combo;
        st.stage = 0;
    }
}
