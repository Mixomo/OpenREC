#include "overlay.h"

#include "i18n.h"

#include <d2d1effects.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_2.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

std::wstring Num(float v, const wchar_t* fmt) {
    if (v < 0) return L"—";
    wchar_t b[64];
    swprintf(b, 64, fmt, v);
    return b;
}

std::wstring Gb(uint64_t bytes) {
    wchar_t b[32];
    swprintf(b, 32, L"%.1f", bytes / (1024.0 * 1024.0 * 1024.0));
    return b;
}

// "NVIDIA GeForce RTX 3090" -> "RTX 3090", "12th Gen Intel(R) Core(TM) i7-12700K" -> "i7-12700K".
std::wstring ShortName(std::wstring s) {
    const wchar_t* drop[] = {L"NVIDIA ", L"GeForce ", L"AMD ", L"Radeon(TM) ", L"Intel(R) ", L"Core(TM) ", L"(R)", L"(TM)",
                             L" CPU", L"Processor", L"with Radeon Graphics", L"Graphics"};
    if (auto at = s.find(L" @"); at != std::wstring::npos) s.erase(at);
    if (auto gen = s.find(L"Gen "); gen != std::wstring::npos && gen < 12) s.erase(0, gen + 4);
    for (const wchar_t* d : drop)
        for (size_t p; (p = s.find(d)) != std::wstring::npos;) s.erase(p, wcslen(d));
    std::wstring out;
    for (wchar_t ch : s)
        if (!(ch == L' ' && (out.empty() || out.back() == L' '))) out += ch;
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out.empty() ? s : out;
}

void Text(ID2D1RenderTarget* rt, IDWriteTextFormat* f, const std::wstring& s, D2D1_RECT_F r, ID2D1Brush* b,
          DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
    if (!rt || !f) return;
    f->SetTextAlignment(align);
    rt->DrawText(s.c_str(), static_cast<UINT32>(s.size()), f, r, b, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

struct Brushes {
    ComPtr<ID2D1SolidColorBrush> text, label, faint, fps, cpu, gpu, ram, graph, graphFill, good, warn, bad;
    void Create(ID2D1RenderTarget* rt, const OverlayConfig& c, float k) {
        auto mk = [&](uint32_t rgb, float a, ComPtr<ID2D1SolidColorBrush>& out) { rt->CreateSolidColorBrush(Rgb(rgb, a, k), &out); };
        mk(c.text, 1, text);
        mk(c.label, 1, label);
        mk(c.text, 0.10f, faint);
        mk(c.fpsColor, 1, fps);
        mk(c.cpuColor, 1, cpu);
        mk(c.gpuColor, 1, gpu);
        mk(c.ramColor, 1, ram);
        mk(c.graph, 1, graph);
        mk(c.graph, 0.16f, graphFill);
        mk(c.good, 1, good);
        mk(c.warn, 1, warn);
        mk(c.bad, 1, bad);
    }
    ID2D1Brush* Fps(const OverlayConfig& c, float v) const {
        if (v < 0) return label.Get();
        return v < c.fpsBad ? bad.Get() : v < c.fpsWarn ? warn.Get() : good.Get();
    }
    ID2D1Brush* Temp(const OverlayConfig& c, float t, float offset = 0) const {
        if (t >= c.tempHot + offset) return bad.Get();
        if (t >= c.tempWarn + offset) return warn.Get();
        return text.Get();
    }
    ID2D1Brush* Load(const OverlayConfig& c, float u) const { return u >= c.loadWarn ? warn.Get() : text.Get(); }
};

// Base sizes of the text styles (pixels at 1080p, font size 100 %).
constexpr float kFontPx[TextKit::Count] = {34.0f, 15.0f, 13.5f, 12.0f, 11.0f};

} // namespace

D2D1_COLOR_F Rgb(uint32_t rgb, float alpha, float boost) {
    return D2D1::ColorF(((rgb >> 16) & 0xFF) / 255.0f * boost, ((rgb >> 8) & 0xFF) / 255.0f * boost, (rgb & 0xFF) / 255.0f * boost, alpha);
}

void PaintPanelBackground(ID2D1RenderTarget* rt, D2D1_RECT_F r, const OverlayConfig& c, float k, float boost) {
    const float radius = c.radius * k;
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
    ComPtr<ID2D1SolidColorBrush> fill, stroke, shine;
    rt->CreateSolidColorBrush(Rgb(c.bg, c.opacity / 100.0f, boost), &fill);
    rt->CreateSolidColorBrush(Rgb(0xFFFFFF, 0.09f, boost), &stroke);
    rt->FillRoundedRectangle(rr, fill.Get());
    // Fluent card: hairline border, slightly brighter at the top edge
    const float hw = std::max(1.0f, k) * 0.5f;
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + hw, r.top + hw, r.right - hw, r.bottom - hw), radius, radius),
                             stroke.Get(), 2 * hw);
    rt->CreateSolidColorBrush(Rgb(0xFFFFFF, 0.06f, boost), &shine);
    rt->DrawLine(D2D1::Point2F(r.left + radius, r.top + 2 * hw), D2D1::Point2F(r.right - radius, r.top + 2 * hw), shine.Get(), 2 * hw);
}

POINT PlacePanel(const PanelPlacement& p, RECT area, SIZE size, int margin) {
    const LONG aw = area.right - area.left, ah = area.bottom - area.top;
    POINT pt{area.left + margin, area.top + margin};
    if (p.custom) {
        pt.x = area.left + static_cast<LONG>(p.x * aw);
        pt.y = area.top + static_cast<LONG>(p.y * ah);
    } else {
        if (p.corner == OverlayCorner::TopRight || p.corner == OverlayCorner::BottomRight) pt.x = area.right - size.cx - margin;
        if (p.corner == OverlayCorner::BottomLeft || p.corner == OverlayCorner::BottomRight) pt.y = area.bottom - size.cy - margin;
    }
    pt.x = std::clamp<LONG>(pt.x, area.left, std::max(area.left, area.right - size.cx));
    pt.y = std::clamp<LONG>(pt.y, area.top, std::max(area.top, area.bottom - size.cy));
    return pt;
}

// ---------------------------------------------------------------- text

bool TextKit::Init(std::wstring& error) {
    if (dwrite_) return true;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) {
        error = trw(L"DirectWrite no disponible", L"DirectWrite unavailable");
        return false;
    }
    return true;
}

void TextKit::Ensure(const std::wstring& family, float px) {
    if (px == px_ && family == family_ && formats_[0]) return;
    const DWRITE_FONT_WEIGHT weights[Count] = {DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_WEIGHT_NORMAL,
                                               DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_WEIGHT_NORMAL};
    for (int i = 0; i < Count; ++i) {
        formats_[i].Reset();
        // unknown families fall back to the system font inside DirectWrite
        dwrite_->CreateTextFormat(family.empty() ? L"Segoe UI" : family.c_str(), nullptr, weights[i], DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL, std::max(4.0f, kFontPx[i] * px), L"en-us", &formats_[i]);
        if (!formats_[i]) continue;
        formats_[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        formats_[i]->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ellipsis;
        dwrite_->CreateEllipsisTrimmingSign(formats_[i].Get(), &ellipsis);
        formats_[i]->SetTrimming(&trim, ellipsis.Get());
    }
    family_ = family;
    px_ = px;
}

float TextKit::TextWidth(Size s, const std::wstring& text) {
    if (!formats_[s]) return 0;
    ComPtr<IDWriteTextLayout> layout;
    formats_[s]->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), formats_[s].Get(), 10000, 1000, &layout)))
        return 0;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

// ---------------------------------------------------------------- metrics panel

float OverlayPainter::Width(const OverlayStyle& s) const {
    const OverlayConfig& c = *s.cfg;
    const float base = c.layout == OverlayLayout::Full ? 380.0f : c.layout == OverlayLayout::Compact ? 330.0f : 230.0f;
    return std::round(base * (c.width / 100.0f) * (c.fontSize / 100.0f) * s.scale);
}

D2D1_SIZE_F OverlayPainter::Measure(const OverlayData& d, const OverlayStyle& s) {
    text_.Ensure(s.cfg->font, s.scale * s.cfg->fontSize / 100.0f);
    return D2D1::SizeF(Width(s), std::ceil(Layout(nullptr, D2D1::Point2F(0, 0), d, s)));
}

void OverlayPainter::Paint(ID2D1RenderTarget* rt, D2D1_POINT_2F o, const OverlayData& d, const OverlayStyle& s) {
    text_.Ensure(s.cfg->font, s.scale * s.cfg->fontSize / 100.0f);
    if (!text_.Get(TextKit::Hero)) return;
    const float h = std::ceil(Layout(nullptr, o, d, s));
    PaintPanelBackground(rt, D2D1::RectF(o.x, o.y, o.x + Width(s), o.y + h), *s.cfg, s.scale, s.boost);
    Layout(rt, o, d, s);
}

// Draws when `rt` is set; always returns the panel height in pixels.
float OverlayPainter::Layout(ID2D1RenderTarget* rt, D2D1_POINT_2F o, const OverlayData& d, const OverlayStyle& st) {
    const OverlayConfig& c = *st.cfg;
    const float k = st.scale, fk = k * c.fontSize / 100.0f;
    const float W = Width(st), pad = 16 * k, gap = 10 * k;
    const float x0 = o.x + pad, x1 = o.x + W - pad;
    float y = o.y + pad;
    const FrameMetrics& f = d.frames;
    const SensorSnapshot& sn = d.sensors;
    auto H = [&](TextKit::Size s) { return std::ceil(kFontPx[s] * fk * 1.42f); };
    auto F = [&](TextKit::Size s) { return text_.Get(s); };
    Brushes b;
    if (rt) b.Create(rt, c, st.boost);
    auto T = [&](TextKit::Size s, const std::wstring& str, float l, float r, float top, ID2D1Brush* br,
                 DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING) {
        if (rt) Text(rt, F(s), str, D2D1::RectF(l, top, r, top + H(s)), br, al);
    };
    // text runs on one line, each in its own colour
    auto Runs = [&](TextKit::Size s, const std::vector<std::pair<std::wstring, ID2D1Brush*>>& runs, float l, float r, float top) {
        float x = l;
        for (auto& [str, br] : runs) {
            if (x >= r) break;
            T(s, str, x, r, top, br);
            x += text_.TextWidth(s, str);
        }
    };
    const bool lowFps = f.valid;

    // frame-time graph: area under the curve, average line, stutters in the "bad" colour
    auto Graph = [&](float gh) {
        if (rt) {
            ComPtr<ID2D1SolidColorBrush> well;
            rt->CreateSolidColorBrush(Rgb(c.text, 0.06f, st.boost), &well);
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y, x1, y + gh), 6 * k, 6 * k), well.Get());
        }
        if (f.valid && f.history.size() > 1) {
            float maxMs = std::max(f.frameMs * 2.2f, 4.0f);
            for (float v : f.history) maxMs = std::max(maxMs, v * 1.1f);
            const float inset = 3 * k, gw = x1 - x0 - 2 * inset;
            const float step = gw / (f.history.size() - 1);
            const float stutterMs = f.frameMs * c.stutter / 100.0f;
            auto px = [&](size_t i) { return x0 + inset + i * step; };
            auto py = [&](float ms) { return y + gh - 2 * k - (gh - 4 * k) * std::min(ms / maxMs, 1.0f); };
            int stutters = 0;
            for (float v : f.history) stutters += v > stutterMs ? 1 : 0;
            if (rt) {
                ComPtr<ID2D1Factory> fac;
                rt->GetFactory(&fac);
                ComPtr<ID2D1PathGeometry> area;
                ComPtr<ID2D1GeometrySink> sink;
                if (fac && SUCCEEDED(fac->CreatePathGeometry(&area)) && SUCCEEDED(area->Open(&sink))) {
                    sink->BeginFigure(D2D1::Point2F(px(0), y + gh - 2 * k), D2D1_FIGURE_BEGIN_FILLED);
                    for (size_t i = 0; i < f.history.size(); ++i) sink->AddLine(D2D1::Point2F(px(i), py(f.history[i])));
                    sink->AddLine(D2D1::Point2F(px(f.history.size() - 1), y + gh - 2 * k));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    rt->FillGeometry(area.Get(), b.graphFill.Get());
                }
                const float avgY = py(f.frameMs);
                rt->DrawLine(D2D1::Point2F(x0 + inset, avgY), D2D1::Point2F(x1 - inset, avgY), b.faint.Get(), 1.0f * k);
                for (size_t i = 1; i < f.history.size(); ++i) {
                    const bool spike = f.history[i] > stutterMs;
                    rt->DrawLine(D2D1::Point2F(px(i - 1), py(f.history[i - 1])), D2D1::Point2F(px(i), py(f.history[i])),
                                 spike ? b.bad.Get() : b.graph.Get(), (spike ? 2.0f : 1.4f) * k);
                }
            }
            T(TextKit::Micro, Num(maxMs, L"%.0f ms"), x0 + 6 * k, x1, y + 2 * k, b.label.Get());
            if (stutters > 0)
                T(TextKit::Micro, std::to_wstring(stutters) + trw(L" tirones", L" stutters"), x0, x1 - 6 * k, y + 2 * k, b.bad.Get(),
                  DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
        y += gh;
    };

    // big FPS number, "FPS" right after it
    auto HeroFps = [&](float left, float right, bool alignRight) {
        if (!f.valid) {
            T(TextKit::Title, trw(L"Esperando fotogramas…", L"Waiting for frames…"), left, right, y + (H(TextKit::Hero) - H(TextKit::Title)) / 2,
              b.label.Get(), alignRight ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
            return;
        }
        const std::wstring n = Num(f.fps, L"%.0f");
        const float nw = text_.TextWidth(TextKit::Hero, n), uw = text_.TextWidth(TextKit::Caption, L"FPS");
        const float hx = alignRight ? right - uw - 5 * k - nw : left;
        T(TextKit::Hero, n, hx, hx + nw + 2 * k, y, b.Fps(c, f.fps));
        T(TextKit::Caption, L"FPS", hx + nw + 5 * k, hx + nw + 5 * k + uw + 2 * k, y + H(TextKit::Hero) * 0.52f - H(TextKit::Caption) * 0.35f,
          b.fps.Get());
    };

    if (c.layout == OverlayLayout::Minimal) {
        HeroFps(x0, x1, false);
        if (f.valid) {
            T(TextKit::Title, Num(f.frameMs, L"%.1f ms"), x0, x1, y + (H(TextKit::Hero) - H(TextKit::Title)) / 2, b.text.Get(),
              DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
        y += H(TextKit::Hero);
        if (c.showGraph) {
            y += gap * 0.5f;
            Graph(30 * k);
        }
        return y + pad - o.y;
    }

    if (c.layout == OverlayLayout::Compact) {
        // header: API + frame time on the left, the FPS on the right (like a classic OSD)
        const float hh = H(TextKit::Hero);
        // "D3D12 x64", or "chrome.exe · x64" when the graphics API could not be told
        const bool apiKnown = f.api.find(L' ') != std::wstring::npos;
        std::wstring head = apiKnown ? f.api : f.app;
        if (!apiKnown && !f.api.empty()) head += (head.empty() ? L"" : L"  ·  ") + f.api;
        if (head.empty()) head = L"—";
        T(TextKit::Caption, head, x0, x1 - 120 * k, y + hh * 0.5f - H(TextKit::Caption), b.label.Get());
        T(TextKit::Caption, f.valid ? Num(f.frameMs, L"%.1f ms") : L"", x0, x1 - 120 * k, y + hh * 0.5f, b.text.Get());
        HeroFps(x0, x1, true);
        y += hh + gap * 0.6f;
        if (c.showGraph) {
            Graph(40 * k);
            y += gap;
        }
        const float labelW = 76 * fk, colW = (x1 - x0 - labelW) / 2;
        const float cg = x0 + labelW, cc = cg + colW;
        if (c.showGpu || c.showCpu) {
            if (c.showGpu) T(TextKit::Title, L"GPU", cg, cg + colW, y, b.gpu.Get());
            if (c.showCpu) T(TextKit::Title, L"CPU", cc, x1, y, b.cpu.Get());
            y += H(TextKit::Title);
            if (c.showNames) {
                if (c.showGpu) T(TextKit::Micro, ShortName(sn.gpuName), cg, cg + colW - 6 * k, y, b.label.Get());
                if (c.showCpu) T(TextKit::Micro, ShortName(sn.cpuName), cc, x1, y, b.label.Get());
                y += H(TextKit::Micro);
            }
            y += gap * 0.4f;
            auto Row = [&](const wchar_t* label, const std::wstring& gv, ID2D1Brush* gb, const std::wstring& cv, ID2D1Brush* cb) {
                const bool hasG = c.showGpu && gv != L"—", hasC = c.showCpu && cv != L"—";
                if (!hasG && !hasC) return;
                T(TextKit::Body, label, x0, cg - 4 * k, y, b.label.Get());
                if (c.showGpu) T(TextKit::Body, gv, cg, cg + colW - 6 * k, y, gb);
                if (c.showCpu) T(TextKit::Body, cv, cc, x1, y, cb);
                y += H(TextKit::Body) + 2 * k;
            };
            Row(trw(L"Reloj", L"Clock"), Num(sn.gpuMhz, L"%.0f MHz"), b.text.Get(), Num(sn.cpuMhz, L"%.0f MHz"), b.text.Get());
            Row(trw(L"Temp.", L"Temp"), Num(sn.gpuTempC, L"%.0f °C"), b.Temp(c, sn.gpuTempC), Num(sn.cpuTempC, L"%.0f °C"), b.Temp(c, sn.cpuTempC));
            Row(trw(L"Potencia", L"Power"), Num(sn.gpuWatts, L"%.0f W"), b.text.Get(), Num(sn.cpuWatts, L"%.0f W"), b.text.Get());
            {
                std::wstring cu = Num(sn.cpuUsage, L"%.0f %%");
                if (sn.cpuMaxCoreUsage >= 0 && sn.cpuUsage >= 0) cu += L" / " + Num(sn.cpuMaxCoreUsage, L"%.0f %%");
                Row(trw(L"Uso", L"Usage"), Num(sn.gpuUsage, L"%.0f %%"), b.Load(c, sn.gpuUsage), cu, b.Load(c, sn.cpuMaxCoreUsage));
            }
            if (c.showRam) {
                const std::wstring vram = sn.vramTotal ? Gb(sn.vramUsed) + L" / " + Gb(sn.vramTotal) + L" GB" : L"—";
                const std::wstring ram = sn.ramTotal ? Gb(sn.ramUsed) + L" / " + Gb(sn.ramTotal) + L" GB" : L"—";
                const float vp = sn.vramTotal ? 100.0f * sn.vramUsed / sn.vramTotal : 0, rp = sn.ramTotal ? 100.0f * sn.ramUsed / sn.ramTotal : 0;
                Row(trw(L"Memoria", L"Memory"), vram, b.Load(c, vp), ram, b.Load(c, rp));
            }
            Row(trw(L"Ventilador", L"Fan"), Num(sn.gpuFanPct, L"%.0f %%"), b.text.Get(), L"—", b.text.Get());
            Row(trw(L"Punto caliente", L"Hotspot"), Num(sn.gpuHotspotC, L"%.0f °C"), b.Temp(c, sn.gpuHotspotC, 10), L"—", b.text.Get());
            Row(trw(L"Temp mem", L"Mem temp"), Num(sn.gpuMemTempC, L"%.0f °C"), b.Temp(c, sn.gpuMemTempC, 15), L"—", b.text.Get());
        }
    } else {
        // ---- Full layout
        const float hh = H(TextKit::Hero);
        HeroFps(x0, x1, false);
        if (f.valid) {
            T(TextKit::Title, Num(f.frameMs, L"%.1f ms"), x0, x1, y + hh * 0.5f - H(TextKit::Title) * 0.78f, b.text.Get(),
              DWRITE_TEXT_ALIGNMENT_TRAILING);
            T(TextKit::Micro, trw(L"tiempo de fotograma", L"frame time"), x0, x1, y + hh * 0.5f + H(TextKit::Micro) * 0.1f, b.label.Get(),
              DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
        y += hh + gap * 0.5f;
        if (c.showStats) {   // stat tiles: label above value
            const wchar_t* labels[5] = {trw(L"MEDIA", L"AVG"), L"MIN", L"MAX", L"1% LOW", L"0.1% LOW"};
            const float vals[5] = {lowFps ? f.avgFps : -1, lowFps ? f.minFps : -1, lowFps ? f.maxFps : -1, lowFps ? f.low1 : -1,
                                   lowFps ? f.low01 : -1};
            const float tw = (x1 - x0) / 5;
            for (int i = 0; i < 5; ++i) {
                const float tx = x0 + i * tw;
                T(TextKit::Micro, labels[i], tx, tx + tw - 4 * k, y, b.label.Get());
                T(TextKit::Body, Num(vals[i], L"%.0f"), tx, tx + tw - 4 * k, y + H(TextKit::Micro), i >= 1 && i != 2 ? b.Fps(c, vals[i]) : b.text.Get());
            }
            y += H(TextKit::Micro) + H(TextKit::Body) + gap * 0.6f;
        }
        if (c.showGraph) {
            Graph(52 * k);
            y += gap * 0.6f;
        }
        if (c.showApp) {
            std::wstring line = f.app;
            if (!f.api.empty()) line += (line.empty() ? L"" : L"  ·  ") + f.api;
            if (f.valid) line += (line.empty() ? L"" : L"  ·  ") + (!f.source.empty() ? f.source
                                                                     : std::wstring(f.fromApp ? trw(L"presentaciones (ETW)", L"presents (ETW)")
                                                                                              : trw(L"cambios de la captura", L"capture changes")));
            T(TextKit::Micro, line, x0, x1, y, b.label.Get());
            y += H(TextKit::Micro) + gap * 0.4f;
        }
        if (c.showCpu || c.showGpu || c.showRam) {
            if (rt) rt->DrawLine(D2D1::Point2F(x0, y + gap * 0.5f), D2D1::Point2F(x1, y + gap * 0.5f), b.faint.Get(), std::max(1.0f, k));
            y += gap;
        }
        // unit rows: fixed value columns so numbers do not jump around
        const float lw = 52 * fk, cw = (x1 - x0 - lw) / 4;
        auto UnitRow = [&](const wchar_t* label, ID2D1Brush* lb, float usage, float mhz, float watts, float temp, float maxCore) {
            T(TextKit::Title, label, x0, x0 + lw, y, lb);
            const float ty = y + (H(TextKit::Title) - H(TextKit::Body)) / 2;
            float cx = x0 + lw;
            T(TextKit::Body, Num(usage, L"%.0f %%"), cx, cx + cw - 6 * k, ty, b.Load(c, maxCore >= 0 ? maxCore : usage),
              DWRITE_TEXT_ALIGNMENT_TRAILING);
            cx += cw;
            T(TextKit::Body, mhz < 0 ? L"—" : Num(mhz / 1000.0f, L"%.2f GHz"), cx, cx + cw - 6 * k, ty, b.text.Get(),
              DWRITE_TEXT_ALIGNMENT_TRAILING);
            cx += cw;
            T(TextKit::Body, Num(watts, L"%.0f W"), cx, cx + cw - 6 * k, ty, b.text.Get(), DWRITE_TEXT_ALIGNMENT_TRAILING);
            cx += cw;
            T(TextKit::Body, Num(temp, L"%.0f °C"), cx, x1, ty, b.Temp(c, temp), DWRITE_TEXT_ALIGNMENT_TRAILING);
            y += H(TextKit::Title);
        };
        if (c.showCpu) {
            UnitRow(L"CPU", b.cpu.Get(), sn.cpuUsage, sn.cpuMhz, sn.cpuWatts, sn.cpuTempC, -1);
            if (c.showNames) {
                std::wstring line = sn.cpuName;
                if (sn.cpuMaxCoreUsage >= 0) line = ShortName(sn.cpuName) + trw(L"  ·  núcleo más cargado ", L"  ·  busiest thread ") +
                                                    Num(sn.cpuMaxCoreUsage, L"%.0f %%");
                T(TextKit::Micro, line, x0, x1, y, b.label.Get());
                y += H(TextKit::Micro);
            }
            y += gap * 0.6f;
        }
        if (c.showGpu) {
            UnitRow(L"GPU", b.gpu.Get(), sn.gpuUsage, sn.gpuMhz, sn.gpuWatts, sn.gpuTempC, -1);
            if (c.showNames) {
                std::wstring g = ShortName(sn.gpuName);
                if (sn.vramTotal) g += L"  ·  VRAM " + Gb(sn.vramUsed) + L" / " + Gb(sn.vramTotal) + L" GB";
                T(TextKit::Micro, g, x0, x1, y, b.label.Get());
                y += H(TextKit::Micro);
            }
            std::vector<std::pair<std::wstring, ID2D1Brush*>> extra;
            auto add = [&](const std::wstring& label, const std::wstring& v, ID2D1Brush* vb) {
                if (!extra.empty()) extra.push_back({L"   ", b.label.Get()});
                extra.push_back({label + L" ", b.label.Get()});
                extra.push_back({v, vb});
            };
            if (sn.gpuFanPct >= 0) add(trw(L"Ventilador", L"Fan"), Num(sn.gpuFanPct, L"%.0f %%"), b.text.Get());
            if (sn.gpuHotspotC >= 0) add(trw(L"Punto caliente", L"Hotspot"), Num(sn.gpuHotspotC, L"%.0f °C"), b.Temp(c, sn.gpuHotspotC, 10));
            if (sn.gpuMemTempC >= 0) add(trw(L"Memoria", L"Memory"), Num(sn.gpuMemTempC, L"%.0f °C"), b.Temp(c, sn.gpuMemTempC, 15));
            if (!extra.empty()) {
                Runs(TextKit::Micro, extra, x0, x1, y);
                y += H(TextKit::Micro);
            }
            y += gap * 0.6f;
        }
        if (c.showRam) {
            T(TextKit::Title, L"RAM", x0, x0 + lw, y, b.ram.Get());
            if (sn.ramTotal) {
                const float pct = 100.0f * sn.ramUsed / sn.ramTotal;
                const float ty = y + (H(TextKit::Title) - H(TextKit::Body)) / 2;
                T(TextKit::Body, Gb(sn.ramUsed) + L" / " + Gb(sn.ramTotal) + L" GB", x0 + lw, x1 - cw, ty, b.text.Get(),
                  DWRITE_TEXT_ALIGNMENT_TRAILING);
                T(TextKit::Body, Num(pct, L"%.0f %%"), x1 - cw, x1, ty, b.Load(c, pct), DWRITE_TEXT_ALIGNMENT_TRAILING);
            }
            y += H(TextKit::Title) + gap * 0.6f;
        }
        if (c.showCpu && sn.cpuTempC < 0 && sn.cpuWatts < 0) {
            T(TextKit::Micro, trw(L"Temperatura y W de CPU: activa PawnIO en Hardware, o abre HWiNFO", L"CPU temperature & W: enable PawnIO in Hardware, or open HWiNFO"),
              x0, x1, y, b.label.Get());
            y += H(TextKit::Micro) + gap * 0.4f;
        }
    }

    // per-core grid (both detailed layouts): label, usage, temperature, usage bar
    if (c.layout != OverlayLayout::Minimal && c.showCores && !sn.cores.empty()) {
        if (c.layout == OverlayLayout::Compact) y += gap * 0.6f;
        const int cols = 4;
        const float cellW = (x1 - x0) / cols, cellH = H(TextKit::Micro) + 9 * k;
        for (size_t i = 0; i < sn.cores.size(); ++i) {
            const CoreSensor& core = sn.cores[i];
            const float cx = x0 + (i % cols) * cellW, cy = y + (i / cols) * cellH;
            const float right = cx + cellW - 8 * k;
            T(TextKit::Micro, core.label, cx, cx + 26 * fk, cy, b.label.Get());
            const float tempW = core.tempC >= 0 ? 26 * fk : 0;
            T(TextKit::Micro, Num(core.usage, L"%.0f%%"), cx + 18 * fk, right - tempW, cy, b.text.Get(), DWRITE_TEXT_ALIGNMENT_TRAILING);
            if (core.tempC >= 0)
                T(TextKit::Micro, Num(core.tempC, L"%.0f°"), right - tempW, right, cy, b.Temp(c, core.tempC), DWRITE_TEXT_ALIGNMENT_TRAILING);
            if (rt) {
                const float by = cy + H(TextKit::Micro) + 1.5f * k, bh = 3 * k;
                rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx, by, right, by + bh), bh / 2, bh / 2), b.faint.Get());
                if (core.usage > 0) {
                    const float u = std::min(core.usage, 100.0f);
                    rt->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(cx, by, cx + std::max(bh, (right - cx) * u / 100.0f), by + bh), bh / 2, bh / 2),
                        u >= c.loadWarn ? b.warn.Get() : b.cpu.Get());
                }
            }
        }
        y += ((sn.cores.size() + cols - 1) / cols) * cellH;
        y += gap * 0.2f;
    } else {
        y -= gap * 0.6f;   // the last section added a gap
    }
    return y + pad - o.y;
}

// ---------------------------------------------------------------- burn-in

bool FrameDecorator::Init(ID3D11Device* device, std::wstring& error) {
    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &opts,
                                 reinterpret_cast<void**>(factory_.GetAddressOf())))) {
        error = trw(L"Direct2D no disponible", L"Direct2D unavailable");
        return false;
    }
    ComPtr<IDXGIDevice> dxgi;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(factory_->CreateDevice(dxgi.Get(), &device_)) ||
        FAILED(device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &ctx_))) {
        error = trw(L"Falló la creación del dispositivo Direct2D", L"Direct2D device creation failed");
        return false;
    }
    d3d_ = device;
    device->GetImmediateContext(&d3dCtx_);
    ctx_->CreateEffect(CLSID_D2D1GaussianBlur, &blur_);
    if (blur_) {
        blur_->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
        blur_->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, D2D1_GAUSSIANBLUR_OPTIMIZATION_SPEED);
    }
    return true;
}

ID2D1DeviceContext* FrameDecorator::Begin(ID3D11Texture2D* target) {
    if (!ctx_ || !target) return nullptr;
    D3D11_TEXTURE2D_DESC td{};
    target->GetDesc(&td);
    if (target != bitmapFor_) {
        bitmap_.Reset();
        ComPtr<IDXGISurface> surface;
        if (FAILED(target->QueryInterface(IID_PPV_ARGS(&surface)))) return nullptr;
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                                D2D1::PixelFormat(td.Format, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(ctx_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &bitmap_))) return nullptr;
        bitmapFor_ = target;
        fp16_ = td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
    target_ = target;
    width_ = td.Width;
    height_ = td.Height;
    ctx_->SetTarget(bitmap_.Get());
    ctx_->BeginDraw();
    ctx_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    return ctx_.Get();
}

void FrameDecorator::BlurBehind(D2D1_RECT_F r, float sigma, float corner) {
    if (!ctx_ || !blur_ || !target_ || sigma <= 0.5f) return;
    // copy a margin around the panel so the blur does not fade at its edges
    const LONG m = static_cast<LONG>(std::ceil(sigma * 3));
    const LONG x0 = std::max<LONG>(0, static_cast<LONG>(std::floor(r.left)) - m);
    const LONG y0 = std::max<LONG>(0, static_cast<LONG>(std::floor(r.top)) - m);
    const LONG x1 = std::min<LONG>(width_, static_cast<LONG>(std::ceil(r.right)) + m);
    const LONG y1 = std::min<LONG>(height_, static_cast<LONG>(std::ceil(r.bottom)) + m);
    if (x1 - x0 < 4 || y1 - y0 < 4) return;
    const UINT w = static_cast<UINT>(x1 - x0), h = static_cast<UINT>(y1 - y0);
    D3D11_TEXTURE2D_DESC sd{};
    if (scratch_) scratch_->GetDesc(&sd);
    D3D11_TEXTURE2D_DESC td{};
    target_->GetDesc(&td);
    if (!scratch_ || sd.Width != w || sd.Height != h || sd.Format != td.Format) {
        scratchBmp_.Reset();
        scratch_.Reset();
        D3D11_TEXTURE2D_DESC nd{};
        nd.Width = w;
        nd.Height = h;
        nd.MipLevels = 1;
        nd.ArraySize = 1;
        nd.Format = td.Format;
        nd.SampleDesc = {1, 0};
        nd.Usage = D3D11_USAGE_DEFAULT;
        nd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3d_->CreateTexture2D(&nd, nullptr, &scratch_))) return;
        ComPtr<IDXGISurface> surface;
        scratch_.As(&surface);
        D2D1_BITMAP_PROPERTIES1 props =
            D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(td.Format, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (!surface || FAILED(ctx_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &scratchBmp_))) {
            scratch_.Reset();
            return;
        }
    }
    ctx_->Flush();   // what was drawn so far must be in the texture before the copy
    const D3D11_BOX box{static_cast<UINT>(x0), static_cast<UINT>(y0), 0, static_cast<UINT>(x1), static_cast<UINT>(y1), 1};
    d3dCtx_->CopySubresourceRegion(scratch_.Get(), 0, 0, 0, 0, target_, 0, &box);
    blur_->SetInput(0, scratchBmp_.Get());
    blur_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sigma);
    ComPtr<ID2D1RoundedRectangleGeometry> clip;
    factory_->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, corner, corner), &clip);
    ctx_->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);
    ctx_->DrawImage(blur_.Get(), D2D1::Point2F(static_cast<float>(x0), static_cast<float>(y0)));
    ctx_->PopLayer();
}

void FrameDecorator::End() {
    if (!ctx_ || !target_) return;
    ctx_->EndDraw();
    ctx_->SetTarget(nullptr);
    target_ = nullptr;
}

void DrawMetricsPanel(FrameDecorator& dec, OverlayPainter& painter, const OverlayData& data, const OverlayConfig& cfg, const RECT* area) {
    ID2D1DeviceContext* ctx = nullptr;
    const RECT a = area ? *area : RECT{0, 0, static_cast<LONG>(dec.Width()), static_cast<LONG>(dec.Height())};
    OverlayStyle st;
    st.cfg = &cfg;
    // sized for the height, but kept inside narrow areas (comparison strips)
    st.scale = std::max(0.6f, std::min((a.bottom - a.top) / 1080.0f, (a.right - a.left) / 640.0f)) * cfg.scale / 100.0f;
    st.boost = dec.Boost();
    const D2D1_SIZE_F sz = painter.Measure(data, st);
    const SIZE size{static_cast<LONG>(sz.width), static_cast<LONG>(sz.height)};
    const POINT p = PlacePanel(cfg.place, a, size, static_cast<int>(16 * st.scale));
    const D2D1_RECT_F r = D2D1::RectF(static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.x + size.cx),
                                      static_cast<float>(p.y + size.cy));
    if (cfg.blur && cfg.opacity < 100) dec.BlurBehind(r, cfg.blur * st.scale * 0.6f, cfg.radius * st.scale);
    if ((ctx = dec.Ctx()) != nullptr) painter.Paint(ctx, D2D1::Point2F(r.left, r.top), data, st);
}

// ---------------------------------------------------------------- on-screen panel window

namespace {

struct AccentPolicy { int state; int flags; DWORD gradient; int animation; };
struct CompositionData { int attribute; void* data; SIZE_T size; };
using PFN_SetWindowCompositionAttribute = BOOL(WINAPI*)(HWND, CompositionData*);

void SetAccentBlur(HWND hwnd, bool on) {
    static auto fn = reinterpret_cast<PFN_SetWindowCompositionAttribute>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
    if (!fn) return;
    AccentPolicy ap{on ? 3 /* ACCENT_ENABLE_BLURBEHIND */ : 0, 0, 0, 0};
    CompositionData d{19 /* WCA_ACCENT_POLICY */, &ap, sizeof(ap)};
    fn(hwnd, &d);
}

} // namespace

PanelWindow::~PanelWindow() { Destroy(); }

LRESULT CALLBACK PanelWindow::Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<PanelWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    switch (m) {
        case WM_NCCREATE:
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
            break;
        case WM_NCHITTEST: {
            if (!self || !self->editable_) return HTTRANSPARENT;
            POINT pt{static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l))};
            RECT rc;
            GetWindowRect(h, &rc);
            const int edge = std::max(8, static_cast<int>((rc.bottom - rc.top) / 25));
            if (pt.x >= rc.right - edge * 2 && pt.y >= rc.bottom - edge * 2) return HTBOTTOMRIGHT;
            if (pt.x >= rc.right - edge) return HTRIGHT;
            return HTCAPTION;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ENTERSIZEMOVE:
            if (self) { self->sizeMove_ = true; self->editKind_ = 0; }
            return 0;
        case WM_SIZING:
            if (self) self->editKind_ = w == WMSZ_BOTTOMRIGHT ? 2 : 1;
            if (self && w == WMSZ_BOTTOMRIGHT) {   // scale: keep the aspect ratio
                RECT* r = reinterpret_cast<RECT*>(l);
                RECT cur;
                GetWindowRect(h, &cur);
                const double ar = static_cast<double>(cur.bottom - cur.top) / std::max<LONG>(1, cur.right - cur.left);
                r->bottom = r->top + static_cast<LONG>((r->right - r->left) * ar);
            }
            return TRUE;
        case WM_EXITSIZEMOVE:
            if (self) {
                self->sizeMove_ = false;
                self->editDone_ = true;
                GetWindowRect(h, &self->editRect_);
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(h, m, w, l);
}

bool PanelWindow::Create(HINSTANCE inst, const wchar_t* title, std::wstring& error) {
    if (hwnd_) return true;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
    wc.lpszClassName = L"OpenRecPanel";
    RegisterClassExW(&wc);
    hwnd_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW |
                                WS_EX_NOACTIVATE,
                            wc.lpszClassName, title, WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, this);
    if (!hwnd_) {
        error = trw(L"Falló la creación de la ventana del panel", L"panel window creation failed");
        return false;
    }
    SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    if (!GetEnvironmentVariableW(L"OPENREC_CAPTURE_OWN_UI", nullptr, 0))   // diagnostics: let captures see it
        SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE);
    const DWORD noRound = 1 /* DWMWCP_DONOTROUND */, noBorder = 0xFFFFFFFE /* DWMWA_COLOR_NONE */;
    DwmSetWindowAttribute(hwnd_, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &noRound, sizeof(noRound));
    DwmSetWindowAttribute(hwnd_, 34 /* DWMWA_BORDER_COLOR */, &noBorder, sizeof(noBorder));

    // D3D11 (any GPU, WARP as a fallback) + Direct2D + DirectComposition
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   _countof(levels), D3D11_SDK_VERSION, &d3d_, nullptr, nullptr);
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, _countof(levels),
                               D3D11_SDK_VERSION, &d3d_, nullptr, nullptr);
    ComPtr<IDXGIDevice> dxgi;
    if (FAILED(hr) || FAILED(d3d_.As(&dxgi))) {
        error = trw(L"D3D11 no disponible para el overlay", L"D3D11 unavailable for the overlay");
        Destroy();
        return false;
    }
    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &opts,
                                 reinterpret_cast<void**>(factory_.GetAddressOf()))) ||
        FAILED(factory_->CreateDevice(dxgi.Get(), &d2dDevice_)) ||
        FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &ctx_))) {
        error = trw(L"Direct2D no disponible para el overlay", L"Direct2D unavailable for the overlay");
        Destroy();
        return false;
    }
    ComPtr<IDCompositionDevice> dc;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    if (FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&dc))) || FAILED(dc->CreateTargetForHwnd(hwnd_, TRUE, &target)) ||
        FAILED(dc->CreateVisual(&visual)) || FAILED(target->SetRoot(visual.Get()))) {
        error = trw(L"DirectComposition no disponible", L"DirectComposition unavailable");
        Destroy();
        return false;
    }
    dcompDevice_ = dc;
    dcompTarget_ = target;
    dcompVisual_ = visual;
    return true;
}

bool PanelWindow::EnsureSwapChain(UINT w, UINT h) {
    w = std::max(1u, w);
    h = std::max(1u, h);
    if (swap_ && w == swapW_ && h == swapH_) return true;
    if (swap_) {
        ctx_->SetTarget(nullptr);
        if (FAILED(swap_->ResizeBuffers(2, w, h, DXGI_FORMAT_UNKNOWN, 0))) return false;
    } else {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        d3d_.As(&dxgi);
        if (!dxgi || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = w;
        sd.Height = h;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc = {1, 0};
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (FAILED(factory->CreateSwapChainForComposition(d3d_.Get(), &sd, nullptr, &swap_))) return false;
        ComPtr<IDCompositionVisual> visual;
        ComPtr<IDCompositionDevice> dc;
        dcompVisual_.As(&visual);
        dcompDevice_.As(&dc);
        visual->SetContent(swap_.Get());
        dc->Commit();
    }
    swapW_ = w;
    swapH_ = h;
    return true;
}

void PanelWindow::ApplyBlur(bool on, float corner, int w, int h) {
    if (on != blurOn_) {
        SetAccentBlur(hwnd_, on);
        blurOn_ = on;
        blurW_ = blurH_ = 0;
    }
    if (!on) {
        if (blurCorner_ >= 0) SetWindowRgn(hwnd_, nullptr, TRUE);
        blurCorner_ = -1;
        return;
    }
    if (w == blurW_ && h == blurH_ && corner == blurCorner_) return;
    // the DWM blur covers the whole window: clip the window to the panel's rounded shape
    const int d = static_cast<int>(corner * 2);
    SetWindowRgn(hwnd_, d > 1 ? CreateRoundRectRgn(0, 0, w + 1, h + 1, d, d) : CreateRectRgn(0, 0, w, h), TRUE);
    blurW_ = w;
    blurH_ = h;
    blurCorner_ = corner;
}

void PanelWindow::Present(int x, int y, int w, int h, bool blur, float corner, const std::function<void(ID2D1RenderTarget*)>& paint) {
    if (!hwnd_ || !ctx_) return;
    if (sizeMove_) {   // the user is dragging it: keep its size until the drag ends
        RECT rc;
        GetWindowRect(hwnd_, &rc);
        if (editKind_ != 0) {
            w = rc.right - rc.left;
            h = rc.bottom - rc.top;
        }
    } else {
        SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | (visible_ ? 0 : SWP_SHOWWINDOW));
        visible_ = true;
    }
    if (!EnsureSwapChain(w, h)) return;
    ApplyBlur(blur && !sizeMove_, corner, w, h);
    ComPtr<IDXGISurface> surface;
    ComPtr<ID2D1Bitmap1> bmp;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&surface)))) return;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                                  D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(ctx_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &bmp))) return;
    ctx_->SetTarget(bmp.Get());
    ctx_->BeginDraw();
    ctx_->Clear(D2D1::ColorF(0, 0, 0, 0));
    ctx_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);   // ClearType needs an opaque background
    if (sizeMove_ && editKind_ != 0) {
        // resizing: show the new outline; the content follows when the drag ends
        ComPtr<ID2D1SolidColorBrush> fill;
        ctx_->CreateSolidColorBrush(D2D1::ColorF(0.15f, 0.15f, 0.17f, 0.55f), &fill);
        ctx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 0, (float)w, (float)h), corner, corner), fill.Get());
    } else {
        paint(ctx_.Get());
    }
    if (editable_) {
        ComPtr<ID2D1SolidColorBrush> accent;
        ctx_->CreateSolidColorBrush(D2D1::ColorF(0.93f, 0.25f, 0.27f, 1.0f), &accent);
        ComPtr<ID2D1StrokeStyle> dash;
        const D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                                                                            D2D1_LINE_JOIN_MITER, 10.0f, D2D1_DASH_STYLE_DASH);
        factory_->CreateStrokeStyle(sp, nullptr, 0, &dash);
        ctx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(1, 1, w - 1.0f, h - 1.0f), corner, corner), accent.Get(), 2.0f, dash.Get());
        const float fw = static_cast<float>(w), fh = static_cast<float>(h), grip = 14;
        ctx_->FillRectangle(D2D1::RectF(fw - grip, fh - 4, fw, fh), accent.Get());   // resize grip
        ctx_->FillRectangle(D2D1::RectF(fw - 4, fh - grip, fw, fh), accent.Get());
    }
    ctx_->EndDraw();
    ctx_->SetTarget(nullptr);
    swap_->Present(0, 0);
}

void PanelWindow::SetEditable(bool on) {
    if (!hwnd_ || on == editable_) return;
    editable_ = on;
    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    ex = on ? (ex & ~WS_EX_TRANSPARENT) : (ex | WS_EX_TRANSPARENT);
    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

bool PanelWindow::TakeEdit(RECT& rect, int& kind) {
    if (!editDone_) return false;
    editDone_ = false;
    rect = editRect_;
    kind = editKind_;
    return true;
}

void PanelWindow::Hide() {
    if (hwnd_ && visible_) ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
}

void PanelWindow::Destroy() {
    if (ctx_) ctx_->SetTarget(nullptr);
    swap_.Reset();
    dcompVisual_.Reset();
    dcompTarget_.Reset();
    dcompDevice_.Reset();
    ctx_.Reset();
    d2dDevice_.Reset();
    factory_.Reset();
    d3d_.Reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = editable_ = sizeMove_ = blurOn_ = false;
    blurCorner_ = -1;
    swapW_ = swapH_ = 0;
}

// ---------------------------------------------------------------- metrics overlay on screen

bool OverlayWindow::Create(HINSTANCE inst, std::wstring& error) {
    if (panel_.Hwnd()) return true;
    if (!painter_.Init(error)) return false;
    return panel_.Create(inst, L"OpenREC overlay", error);
}

void OverlayWindow::Show(const OverlayData& data, RECT area, const OverlayConfig& cfg) {
    if (!panel_.Hwnd()) return;
    OverlayStyle st;
    st.cfg = &cfg;
    st.scale = std::max(0.8f, (area.bottom - area.top) / 1080.0f) * cfg.scale / 100.0f;
    st.editing = panel_.Editable();
    const D2D1_SIZE_F sz = painter_.Measure(data, st);
    const SIZE size{static_cast<LONG>(sz.width), static_cast<LONG>(sz.height)};
    lastScale_ = st.scale;
    lastSize_ = size;
    const POINT pos = PlacePanel(cfg.place, area, size, static_cast<int>(16 * st.scale));
    panel_.Present(pos.x, pos.y, size.cx, size.cy, cfg.blur > 0 && cfg.opacity < 100, cfg.radius * st.scale,
                   [&](ID2D1RenderTarget* rt) { painter_.Paint(rt, D2D1::Point2F(0, 0), data, st); });
}

bool OverlayWindow::ApplyEdit(RECT area, OverlayConfig& cfg) {
    RECT r;
    int kind = 0;
    if (!panel_.TakeEdit(r, kind)) return false;
    const float aw = static_cast<float>(std::max<LONG>(1, area.right - area.left));
    const float ah = static_cast<float>(std::max<LONG>(1, area.bottom - area.top));
    if (kind == 1 && lastSize_.cx > 0) {
        cfg.width = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(cfg.width * (r.right - r.left) / double(lastSize_.cx))), 70, 250);
    } else if (kind == 2 && lastSize_.cx > 0) {
        cfg.scale = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(cfg.scale * (r.right - r.left) / double(lastSize_.cx))), 50, 300);
    }
    cfg.place.custom = true;
    cfg.place.x = std::clamp((r.left - area.left) / aw, 0.0f, 1.0f);
    cfg.place.y = std::clamp((r.top - area.top) / ah, 0.0f, 1.0f);
    return true;
}

// ---------------------------------------------------------------- notices (countdown, saved)

bool NoticeWindow::Create(HINSTANCE inst, std::wstring& error) {
    if (panel_.Hwnd()) return true;
    if (!text_.Init(error)) return false;
    return panel_.Create(inst, L"OpenREC notice", error);
}

IDWriteTextFormat* NoticeWindow::Format(float px, bool bold) {
    const int i = bold ? 1 : 0;
    if (!formats_[i] || formatPx_[i] != px) {
        formats_[i].Reset();
        text_.Factory()->CreateTextFormat(L"Segoe UI Variable Display", nullptr, bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, px, L"en-us", &formats_[i]);
        if (formats_[i]) {
            formats_[i]->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            formats_[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        formatPx_[i] = px;
    }
    return formats_[i].Get();
}

namespace {
constexpr float kNoticePi = 3.14159265f;
constexpr uint32_t kNoticeBg = 0x202125, kRecordRed = 0xE5484D, kSavedGreen = 0x6CCB5F;

// Pixels per layout unit for an area (layout sized for 1080p, never smaller).
float NoticeScale(RECT area) { return std::max(1.0f, (area.bottom - area.top) / 1080.0f); }
} // namespace

void NoticeWindow::ShowCountdown(RECT area, int seconds, float fraction) {
    if (!panel_.Hwnd()) return;
    const float sc = NoticeScale(area);
    const int d = static_cast<int>(200 * sc);
    const int x = (area.left + area.right - d) / 2, y = (area.top + area.bottom - d) / 2;
    panel_.Present(x, y, d, d, true, d / 2.0f, [&](ID2D1RenderTarget* rt) {
        const float r = d / 2.0f;
        const D2D1_POINT_2F c{r, r};
        ComPtr<ID2D1SolidColorBrush> b;
        if (FAILED(rt->CreateSolidColorBrush(Rgb(kNoticeBg, 0.80f), &b))) return;
        rt->FillEllipse(D2D1::Ellipse(c, r, r), b.Get());
        const float ringW = 8 * sc, rr = r - ringW;
        b->SetColor(Rgb(0xFFFFFF, 0.16f));
        rt->DrawEllipse(D2D1::Ellipse(c, rr, rr), b.Get(), ringW);
        // what is left of this second, clockwise from the top, in record red
        b->SetColor(Rgb(kRecordRed));
        ComPtr<ID2D1Factory> f;
        rt->GetFactory(&f);
        ComPtr<ID2D1StrokeStyle> roundCaps;
        f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0, &roundCaps);
        if (fraction >= 0.999f) {
            rt->DrawEllipse(D2D1::Ellipse(c, rr, rr), b.Get(), ringW);
        } else if (fraction > 0.002f) {
            ComPtr<ID2D1PathGeometry> path;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(f->CreatePathGeometry(&path)) && SUCCEEDED(path->Open(&sink))) {
                const float a0 = -kNoticePi / 2, a1 = a0 + 2 * kNoticePi * fraction;
                sink->BeginFigure(D2D1::Point2F(c.x + rr * std::cos(a0), c.y + rr * std::sin(a0)), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(c.x + rr * std::cos(a1), c.y + rr * std::sin(a1)), D2D1::SizeF(rr, rr), 0,
                                              D2D1_SWEEP_DIRECTION_CLOCKWISE, fraction > 0.5f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                rt->DrawGeometry(path.Get(), b.Get(), ringW, roundCaps.Get());
            }
        }
        if (IDWriteTextFormat* tf = Format(96 * sc, true)) {
            tf->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            const std::wstring t = std::to_wstring(seconds);
            b->SetColor(Rgb(0xFFFFFF));
            rt->DrawTextW(t.c_str(), static_cast<UINT32>(t.size()), tf, D2D1::RectF(0, -6 * sc, static_cast<float>(d), static_cast<float>(d)), b.Get());
        }
    });
}

void NoticeWindow::ShowMessage(RECT area, bool ok, const std::wstring& title, const std::wstring& detail) {
    if (!panel_.Hwnd()) return;
    const float sc = NoticeScale(area);
    IDWriteTextFormat* tb = Format(17 * sc, true);
    IDWriteTextFormat* tn = Format(13 * sc, false);
    if (!tb || !tn) return;
    tb->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    tn->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    auto width = [&](IDWriteTextFormat* tf, const std::wstring& t) {
        ComPtr<IDWriteTextLayout> l;
        DWRITE_TEXT_METRICS m{};
        if (t.empty() || FAILED(text_.Factory()->CreateTextLayout(t.c_str(), static_cast<UINT32>(t.size()), tf, 8000, 100, &l))) return 0.0f;
        l->GetMetrics(&m);
        return m.widthIncludingTrailingWhitespace;
    };
    const float pad = 16 * sc, badge = 32 * sc, gap = 12 * sc, h = std::round((detail.empty() ? 52 : 64) * sc);
    const float textW = std::max(width(tb, title), width(tn, detail));
    const int maxW = std::max<int>(200, area.right - area.left - static_cast<int>(40 * sc));
    const int w = std::min(maxW, static_cast<int>(pad + badge + gap + textW + pad * 1.3f));
    const int x = (area.left + area.right - w) / 2, y = area.top + static_cast<int>(40 * sc);
    panel_.Present(x, y, w, static_cast<int>(h), true, 14 * sc, [&](ID2D1RenderTarget* rt) {
        ComPtr<ID2D1SolidColorBrush> b;
        if (FAILED(rt->CreateSolidColorBrush(Rgb(kNoticeBg, 0.86f), &b))) return;
        const D2D1_ROUNDED_RECT box{D2D1::RectF(0, 0, static_cast<float>(w), h), 14 * sc, 14 * sc};
        rt->FillRoundedRectangle(box, b.Get());
        b->SetColor(Rgb(0xFFFFFF, 0.10f));
        rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f), 14 * sc, 14 * sc), b.Get(), 1.0f);
        // badge: green disc with a check mark, or red with "!"
        const D2D1_POINT_2F c{pad + badge / 2, h / 2};
        b->SetColor(Rgb(ok ? kSavedGreen : kRecordRed));
        rt->FillEllipse(D2D1::Ellipse(c, badge / 2, badge / 2), b.Get());
        b->SetColor(Rgb(0x0E1A0C));
        const float k = badge / 32;
        if (ok) {
            ComPtr<ID2D1Factory> f;
            rt->GetFactory(&f);
            ComPtr<ID2D1StrokeStyle> roundCaps;
            f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                             D2D1_LINE_JOIN_ROUND), nullptr, 0, &roundCaps);
            const D2D1_POINT_2F p0{c.x - 7.5f * k, c.y + 0.5f * k}, p1{c.x - 2.5f * k, c.y + 5.5f * k}, p2{c.x + 8 * k, c.y - 6 * k};
            rt->DrawLine(p0, p1, b.Get(), 3.2f * k, roundCaps.Get());
            rt->DrawLine(p1, p2, b.Get(), 3.2f * k, roundCaps.Get());
        } else {
            b->SetColor(Rgb(0xFFFFFF));
            rt->FillRectangle(D2D1::RectF(c.x - 1.6f * k, c.y - 8 * k, c.x + 1.6f * k, c.y + 3 * k), b.Get());
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x, c.y + 7 * k), 1.9f * k, 1.9f * k), b.Get());
        }
        const float tx = pad + badge + gap;
        b->SetColor(Rgb(0xF3F3F5));
        if (detail.empty()) {
            rt->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), tb, D2D1::RectF(tx, 0, w - pad * 0.5f, h), b.Get());
        } else {
            rt->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), tb, D2D1::RectF(tx, 9 * sc, w - pad * 0.5f, h / 2 + 2 * sc), b.Get());
            b->SetColor(Rgb(0x9DA1AB));
            rt->DrawTextW(detail.c_str(), static_cast<UINT32>(detail.size()), tn, D2D1::RectF(tx, h / 2 - 1 * sc, w - pad * 0.5f, h - 9 * sc), b.Get(),
                          D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    });
}
