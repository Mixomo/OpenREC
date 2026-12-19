#include "i18n.h"
#include "gif.h"

#include "media_types.h"

#include <mferror.h>
#include <propvarutil.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr double kTicks = 10'000'000.0;   // 100 ns units per second

struct Rgb {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const Rgb& o) const { return r == o.r && g == o.g && b == o.b; }
};

// Perceptual weights of the colour distance (green counts most, blue least).
constexpr int kWr = 3, kWg = 4, kWb = 2;

// ------------------------------------------------------------------ decoding

struct FrameFormat {
    bool p010 = false;
    UINT32 codedW = 0, codedH = 0;
    LONG pitch = 0;                                   // bytes per luma row, from the media type
    UINT32 cropX = 0, cropY = 0, cropW = 0, cropH = 0;   // the displayed area
    bool hdr = false;                                 // SMPTE ST 2084 (PQ), BT.2020
    bool fullRange = false;
    UINT32 matrix = MFVideoTransferMatrix_BT709;
    bool operator==(const FrameFormat& o) const {
        return p010 == o.p010 && codedW == o.codedW && codedH == o.codedH && pitch == o.pitch && cropX == o.cropX && cropY == o.cropY &&
               cropW == o.cropW && cropH == o.cropH && hdr == o.hdr && fullRange == o.fullRange && matrix == o.matrix;
    }
};

// The video stream of a file, decoded to NV12 (8-bit) or P010 (10-bit).
class VideoSource {
public:
    bool Open(const std::wstring& path, std::wstring& err) {
        HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader_);
        if (FAILED(hr)) {
            err = std::wstring(trw(L"No se pudo abrir el archivo. ", L"Could not open the file. ")) + HexHr(hr);
            return false;
        }
        bool found = false;
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> t;
            if (FAILED(reader_->GetNativeMediaType(i, 0, &t))) break;
            GUID major{};
            t->GetMajorType(&major);
            if (major == MFMediaType_Video) { stream_ = i; native_ = t; found = true; break; }
        }
        if (!found) {
            err = trw(L"El archivo no tiene vídeo.", L"The file has no video.");
            return false;
        }
        reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader_->SetStreamSelection(stream_, TRUE);

        PROPVARIANT var;
        PropVariantInit(&var);
        if (SUCCEEDED(reader_->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &var)))
            duration_ = static_cast<double>(var.uhVal.QuadPart) / kTicks;
        PropVariantClear(&var);
        UINT32 num = 0, den = 0;
        if (SUCCEEDED(MFGetAttributeRatio(native_.Get(), MF_MT_FRAME_RATE, &num, &den)) && num && den) fps_ = static_cast<double>(num) / den;
        MFGetAttributeSize(native_.Get(), MF_MT_FRAME_SIZE, &nativeW_, &nativeH_);

        const bool pq = MFGetAttributeUINT32(native_.Get(), MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_Unknown) == MFVideoTransFunc_2084;
        auto want = [&](const GUID& sub) {
            ComPtr<IMFMediaType> t;
            MFCreateMediaType(&t);
            t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            t->SetGUID(MF_MT_SUBTYPE, sub);
            return SUCCEEDED(reader_->SetCurrentMediaType(stream_, nullptr, t.Get()));
        };
        const bool ok = pq ? (want(MFVideoFormat_P010) || want(MFVideoFormat_NV12)) : (want(MFVideoFormat_NV12) || want(MFVideoFormat_P010));
        if (!ok || !ReadFormat()) {
            err = trw(L"Windows no tiene un decodificador para este vídeo (para HEVC o AV1 hacen falta sus extensiones de vídeo de Microsoft Store).",
                      L"Windows has no decoder for this video (HEVC and AV1 need their video extensions from the Microsoft Store).");
            return false;
        }
        return true;
    }

    // Next decoded frame of the stream; false at the end (or on an error, then `hr` is set).
    bool Next(ComPtr<IMFSample>& s, LONGLONG& ts, HRESULT& hr) {
        for (;;) {
            DWORD idx = 0, flags = 0;
            s.Reset();
            hr = reader_->ReadSample(stream_, 0, &idx, &flags, &ts, &s);
            if (FAILED(hr)) return false;
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) ReadFormat();
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) return false;
            if (s) return true;
        }
    }

    bool Seek(LONGLONG t) {
        PROPVARIANT v;
        InitPropVariantFromInt64(t, &v);
        const HRESULT hr = reader_->SetCurrentPosition(GUID_NULL, v);
        PropVariantClear(&v);
        return SUCCEEDED(hr);
    }

    const FrameFormat& Format() const { return f_; }
    double Duration() const { return duration_; }
    double Fps() const { return fps_; }

private:
    bool ReadFormat() {
        ComPtr<IMFMediaType> t;
        if (FAILED(reader_->GetCurrentMediaType(stream_, &t))) return false;
        FrameFormat f;
        GUID sub{};
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        if (sub != MFVideoFormat_NV12 && sub != MFVideoFormat_P010) return false;
        f.p010 = sub == MFVideoFormat_P010;
        if (FAILED(MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &f.codedW, &f.codedH)) || !f.codedW || !f.codedH) return false;
        UINT32 stride = 0;
        f.pitch = SUCCEEDED(t->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) ? std::abs(static_cast<LONG>(stride))
                                                                         : static_cast<LONG>(f.codedW * (f.p010 ? 2 : 1));
        MFVideoArea area{};
        UINT32 got = 0;
        if (SUCCEEDED(t->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof area, &got)) ||
            SUCCEEDED(t->GetBlob(MF_MT_GEOMETRIC_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof area, &got))) {
            f.cropX = static_cast<UINT32>(std::max<int>(0, area.OffsetX.value));
            f.cropY = static_cast<UINT32>(std::max<int>(0, area.OffsetY.value));
            f.cropW = static_cast<UINT32>(std::max<LONG>(0, area.Area.cx));
            f.cropH = static_cast<UINT32>(std::max<LONG>(0, area.Area.cy));
        } else {
            // no aperture: the container's size (e.g. 1080) inside the decoder's padded one (e.g. 1088)
            f.cropW = nativeW_ ? std::min(nativeW_, f.codedW) : f.codedW;
            f.cropH = nativeH_ ? std::min(nativeH_, f.codedH) : f.codedH;
        }
        f.cropX = std::min(f.cropX, f.codedW - 1);
        f.cropY = std::min(f.cropY, f.codedH - 1);
        if (!f.cropW || f.cropX + f.cropW > f.codedW) f.cropW = f.codedW - f.cropX;
        if (!f.cropH || f.cropY + f.cropH > f.codedH) f.cropH = f.codedH - f.cropY;

        auto attr = [&](const GUID& k, UINT32 def) {
            UINT32 v = 0;
            if (SUCCEEDED(t->GetUINT32(k, &v)) && v) return v;
            if (SUCCEEDED(native_->GetUINT32(k, &v)) && v) return v;
            return def;
        };
        f.hdr = attr(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_Unknown) == MFVideoTransFunc_2084;
        f.matrix = attr(MF_MT_YUV_MATRIX, f.hdr ? MFVideoTransferMatrix_BT2020_10
                                          : f.cropH < 720 ? MFVideoTransferMatrix_BT601 : MFVideoTransferMatrix_BT709);
        f.fullRange = attr(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235) == MFNominalRange_0_255;
        f_ = f;
        return true;
    }

    ComPtr<IMFSourceReader> reader_;
    ComPtr<IMFMediaType> native_;
    DWORD stream_ = 0;
    UINT32 nativeW_ = 0, nativeH_ = 0;
    double duration_ = 0, fps_ = 0;
    FrameFormat f_;
};

// ------------------------------------------------------------------ YUV -> scaled RGB

// Converts a decoded frame to 8-bit RGB at the GIF size: each GIF pixel is the average of the video
// pixels it covers (area average: no aliasing when shrinking a lot), then the YUV -> RGB matrix.
class Converter {
public:
    bool Convert(IMFSample* s, const FrameFormat& f, UINT32 ow, UINT32 oh, std::vector<uint8_t>& rgb) {
        if (!(f == f_) || ow != ow_ || oh != oh_) Setup(f, ow, oh);
        rgb.resize(static_cast<size_t>(ow) * oh * 3);
        ComPtr<IMFMediaBuffer> buf;
        DWORD count = 0;
        s->GetBufferCount(&count);
        if (count == 1 ? FAILED(s->GetBufferByIndex(0, &buf)) : FAILED(s->ConvertToContiguousBuffer(&buf))) return false;
        ComPtr<IMF2DBuffer> b2;
        BYTE* base = nullptr;
        LONG pitch = 0;
        DWORD len = 0;
        bool locked2d = false;
        if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->Lock2D(&base, &pitch))) {
            locked2d = true;
        } else {
            if (FAILED(buf->Lock(&base, nullptr, &len))) return false;
            pitch = f.pitch;
        }
        bool ok = pitch > 0;
        if (ok && !locked2d) ok = static_cast<size_t>(len) >= static_cast<size_t>(pitch) * f.codedH * 3 / 2;   // NV12 / P010: luma + half-height chroma
        if (ok) {
            const BYTE* uv = base + static_cast<size_t>(pitch) * f.codedH;
            if (f.p010) Run<true>(base, uv, pitch, rgb.data());
            else Run<false>(base, uv, pitch, rgb.data());
        }
        if (locked2d) b2->Unlock2D();
        else buf->Unlock();
        return ok;
    }

private:
    void Setup(const FrameFormat& f, UINT32 ow, UINT32 oh) {
        f_ = f;
        ow_ = ow;
        oh_ = oh;
        auto boxes = [](UINT32 off, UINT32 src, UINT32 dst, std::vector<UINT32>& a, std::vector<UINT32>& b) {
            a.resize(dst);
            b.resize(dst);
            for (UINT32 i = 0; i < dst; ++i) {
                a[i] = off + static_cast<UINT32>(static_cast<uint64_t>(i) * src / dst);
                b[i] = std::max(a[i] + 1, off + static_cast<UINT32>(static_cast<uint64_t>(i + 1) * src / dst));
            }
        };
        boxes(f.cropX, f.cropW, ow, x0_, x1_);
        boxes(f.cropY, f.cropH, oh, y0_, y1_);

        const float maxV = f.p010 ? 1023.0f : 255.0f, k = f.p010 ? 4.0f : 1.0f;
        yOff_ = f.fullRange ? 0.0f : 16 * k;
        yScale_ = 1.0f / (f.fullRange ? maxV : 219 * k);
        cOff_ = 128 * k;
        cScale_ = 1.0f / (f.fullRange ? maxV : 224 * k);
        float kr = 0.2126f, kb = 0.0722f;   // BT.709
        if (f.matrix == MFVideoTransferMatrix_BT601) { kr = 0.299f; kb = 0.114f; }
        else if (f.matrix == MFVideoTransferMatrix_BT2020_10 || f.matrix == MFVideoTransferMatrix_BT2020_12) { kr = 0.2627f; kb = 0.0593f; }
        else if (f.matrix == MFVideoTransferMatrix_SMPTE240M) { kr = 0.212f; kb = 0.087f; }
        const float kg = 1 - kr - kb;
        crR_ = 2 * (1 - kr);
        cbB_ = 2 * (1 - kb);
        cbG_ = 2 * kb * (1 - kb) / kg;
        crG_ = 2 * kr * (1 - kr) / kg;

        if (f.hdr) {
            // PQ (SMPTE ST 2084) -> linear, relative to the BT.2408 reference white of 203 nits
            pq_.resize(4096);
            const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
            for (int i = 0; i < 4096; ++i) {
                const double e = std::pow(i / 4095.0, 1 / m2);
                pq_[i] = static_cast<float>(std::pow(std::max(e - c1, 0.0) / (c2 - c3 * e), 1 / m1) * 10000.0 / 203.0);
            }
            srgb_.resize(4096);
            for (int i = 0; i < 4096; ++i) {
                const double l = i / 4095.0;
                const double v = l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055;
                srgb_[i] = static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255));
            }
        }
    }

    static uint8_t To8(float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); }

    void Hdr(float r, float g, float b, uint8_t* out) const {
        auto lin = [&](float v) { return pq_[static_cast<size_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 4095.0f))]; };
        const float R = lin(r), G = lin(g), B = lin(b);
        // BT.2020 -> BT.709 primaries
        float r7 = std::max(0.0f, 1.6605f * R - 0.5876f * G - 0.0728f * B);
        float g7 = std::max(0.0f, -0.1246f * R + 1.1329f * G - 0.0083f * B);
        float b7 = std::max(0.0f, -0.0182f * R - 0.1006f * G + 1.1187f * B);
        // soft roll-off of the highlights above 90 % of SDR white, keeping the hue
        const float m = std::max({r7, g7, b7}), knee = 0.9f;
        if (m > knee) {
            const float nm = knee + (1 - knee) * (1 - std::exp(-(m - knee) / (1 - knee)));
            const float sc = nm / m;
            r7 *= sc; g7 *= sc; b7 *= sc;
        }
        auto enc = [&](float v) { return srgb_[static_cast<size_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 4095.0f))]; };
        out[0] = enc(r7);
        out[1] = enc(g7);
        out[2] = enc(b7);
    }

    template <bool P10>
    void Run(const BYTE* yPlane, const BYTE* uvPlane, LONG pitch, uint8_t* out) const {
        auto ld = [](const BYTE* row, UINT32 i) -> UINT32 {
            if constexpr (P10) return reinterpret_cast<const uint16_t*>(row)[i] >> 6;
            else return row[i];
        };
        const UINT32 chromaRows = f_.codedH / 2, chromaCols = f_.codedW / 2;
        for (UINT32 oy = 0; oy < oh_; ++oy) {
            const UINT32 y0 = y0_[oy], y1 = y1_[oy];
            const UINT32 cy0 = std::min(y0 / 2, chromaRows - 1), cy1 = std::min(std::max(cy0 + 1, (y1 + 1) / 2), chromaRows);
            for (UINT32 ox = 0; ox < ow_; ++ox) {
                const UINT32 x0 = x0_[ox], x1 = x1_[ox];
                const UINT32 cx0 = std::min(x0 / 2, chromaCols - 1), cx1 = std::min(std::max(cx0 + 1, (x1 + 1) / 2), chromaCols);
                UINT32 sy = 0, su = 0, sv = 0;
                for (UINT32 y = y0; y < y1; ++y) {
                    const BYTE* row = yPlane + static_cast<size_t>(y) * pitch;
                    for (UINT32 x = x0; x < x1; ++x) sy += ld(row, x);
                }
                for (UINT32 y = cy0; y < cy1; ++y) {
                    const BYTE* row = uvPlane + static_cast<size_t>(y) * pitch;
                    for (UINT32 x = cx0; x < cx1; ++x) {
                        su += ld(row, 2 * x);
                        sv += ld(row, 2 * x + 1);
                    }
                }
                const float ny = static_cast<float>((y1 - y0) * (x1 - x0)), nc = static_cast<float>((cy1 - cy0) * (cx1 - cx0));
                const float Y = (sy / ny - yOff_) * yScale_;
                const float Cb = (su / nc - cOff_) * cScale_, Cr = (sv / nc - cOff_) * cScale_;
                const float r = Y + crR_ * Cr, g = Y - cbG_ * Cb - crG_ * Cr, b = Y + cbB_ * Cb;
                uint8_t* o = out + (static_cast<size_t>(oy) * ow_ + ox) * 3;
                if (f_.hdr) {
                    Hdr(r, g, b, o);
                } else {
                    o[0] = To8(r);
                    o[1] = To8(g);
                    o[2] = To8(b);
                }
            }
        }
    }

    FrameFormat f_{};
    UINT32 ow_ = 0, oh_ = 0;
    std::vector<UINT32> x0_, x1_, y0_, y1_;
    float yOff_ = 0, yScale_ = 1, cOff_ = 0, cScale_ = 1, crR_ = 0, cbB_ = 0, cbG_ = 0, crG_ = 0;
    std::vector<float> pq_;
    std::vector<uint8_t> srgb_;
};

// ------------------------------------------------------------------ palette

struct Histogram {
    static constexpr size_t kBins = 1 << 15;   // 5 bits per channel
    std::vector<uint64_t> n = std::vector<uint64_t>(kBins), r = n, g = n, b = n;
    void Clear() {
        std::fill(n.begin(), n.end(), 0);
        std::fill(r.begin(), r.end(), 0);
        std::fill(g.begin(), g.end(), 0);
        std::fill(b.begin(), b.end(), 0);
    }
    void Add(const uint8_t* rgb, size_t pixels) {
        for (size_t i = 0; i < pixels; ++i, rgb += 3) {
            const size_t k = (static_cast<size_t>(rgb[0] >> 3) << 10) | (static_cast<size_t>(rgb[1] >> 3) << 5) | (rgb[2] >> 3);
            ++n[k];
            r[k] += rgb[0];
            g[k] += rgb[1];
            b[k] += rgb[2];
        }
    }
};

int Dist(int r, int g, int b, const Rgb& c) {
    const int dr = r - c.r, dg = g - c.g, db = b - c.b;
    return kWr * dr * dr + kWg * dg * dg + kWb * db * db;
}

// Median cut (always splitting the box with the largest weighted error, along its widest channel),
// then `iterations` rounds of k-means on the histogram bins.
std::vector<Rgb> BuildPalette(const Histogram& h, size_t count, int iterations) {
    struct Bin {
        float c[3];
        double w;
    };
    std::vector<Bin> bins;
    for (size_t k = 0; k < Histogram::kBins; ++k)
        if (h.n[k]) {
            const double n = static_cast<double>(h.n[k]);
            bins.push_back({{static_cast<float>(h.r[k] / n), static_cast<float>(h.g[k] / n), static_cast<float>(h.b[k] / n)}, n});
        }
    std::vector<Rgb> pal;
    auto toRgb = [](double r, double g, double b) {
        return Rgb{static_cast<uint8_t>(std::lround(std::clamp(r, 0.0, 255.0))), static_cast<uint8_t>(std::lround(std::clamp(g, 0.0, 255.0))),
                   static_cast<uint8_t>(std::lround(std::clamp(b, 0.0, 255.0)))};
    };
    if (bins.empty()) return {Rgb{}};
    if (bins.size() <= count) {
        for (const Bin& b : bins) pal.push_back(toRgb(b.c[0], b.c[1], b.c[2]));
        return pal;
    }
    struct Box {
        size_t lo, hi;
        double score = 0, mean[3]{};
        int axis = 0;
    };
    const double wch[3] = {kWr, kWg, kWb};
    auto stats = [&](Box& bx) {
        double w = 0, s[3]{}, q[3]{};
        for (size_t i = bx.lo; i < bx.hi; ++i)
            for (int c = 0; c < 3; ++c) {
                s[c] += bins[i].c[c] * bins[i].w;
                q[c] += static_cast<double>(bins[i].c[c]) * bins[i].c[c] * bins[i].w;
            }
        for (size_t i = bx.lo; i < bx.hi; ++i) w += bins[i].w;
        double best = -1;
        bx.score = 0;
        for (int c = 0; c < 3; ++c) {
            bx.mean[c] = s[c] / w;
            const double var = std::max(0.0, q[c] / w - bx.mean[c] * bx.mean[c]) * wch[c];
            bx.score += var * w;
            if (var > best) { best = var; bx.axis = c; }
        }
        if (bx.hi - bx.lo < 2) bx.score = 0;
    };
    std::vector<Box> boxes(1);
    boxes[0].lo = 0;
    boxes[0].hi = bins.size();
    stats(boxes[0]);
    while (boxes.size() < count) {
        auto it = std::max_element(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) { return a.score < b.score; });
        if (it->score <= 0) break;
        Box bx = *it;
        const int ax = bx.axis;
        std::sort(bins.begin() + static_cast<std::ptrdiff_t>(bx.lo), bins.begin() + static_cast<std::ptrdiff_t>(bx.hi),
                  [ax](const Bin& a, const Bin& b) { return a.c[ax] < b.c[ax]; });
        double total = 0, acc = 0;
        for (size_t i = bx.lo; i < bx.hi; ++i) total += bins[i].w;
        size_t m = bx.lo + 1;
        for (size_t i = bx.lo; i < bx.hi - 1; ++i) {
            acc += bins[i].w;
            m = i + 1;
            if (acc >= total / 2) break;
        }
        Box a{bx.lo, m}, b{m, bx.hi};
        stats(a);
        stats(b);
        *it = a;
        boxes.push_back(b);
    }
    for (const Box& bx : boxes) pal.push_back(toRgb(bx.mean[0], bx.mean[1], bx.mean[2]));

    for (int iter = 0; iter < iterations; ++iter) {
        std::vector<double> s(pal.size() * 4, 0.0);
        for (const Bin& b : bins) {
            const int r = static_cast<int>(b.c[0] + 0.5f), g = static_cast<int>(b.c[1] + 0.5f), bl = static_cast<int>(b.c[2] + 0.5f);
            size_t best = 0;
            int bd = INT32_MAX;
            for (size_t p = 0; p < pal.size(); ++p) {
                const int d = Dist(r, g, bl, pal[p]);
                if (d < bd) { bd = d; best = p; }
            }
            s[best * 4] += b.c[0] * b.w;
            s[best * 4 + 1] += b.c[1] * b.w;
            s[best * 4 + 2] += b.c[2] * b.w;
            s[best * 4 + 3] += b.w;
        }
        for (size_t p = 0; p < pal.size(); ++p)
            if (s[p * 4 + 3] > 0) pal[p] = toRgb(s[p * 4] / s[p * 4 + 3], s[p * 4 + 1] / s[p * 4 + 3], s[p * 4 + 2] / s[p * 4 + 3]);
    }
    return pal;
}

// Nearest palette colour, cached at 6 bits per channel.
class Mapper {
public:
    void Reset(const std::vector<Rgb>& pal) {
        pal_ = &pal;
        if (stamp_.empty()) {
            stamp_.assign(1 << 18, 0);
            val_.assign(1 << 18, 0);
        }
        if (++gen_ == 0) {   // wrapped: clear the stamps
            std::fill(stamp_.begin(), stamp_.end(), 0);
            gen_ = 1;
        }
    }
    uint8_t Nearest(int r, int g, int b) {
        const size_t k = (static_cast<size_t>(r >> 2) << 12) | (static_cast<size_t>(g >> 2) << 6) | static_cast<size_t>(b >> 2);
        if (stamp_[k] == gen_) return val_[k];
        const int cr = (r & ~3) + 2, cg = (g & ~3) + 2, cb = (b & ~3) + 2;
        int bd = INT32_MAX;
        uint8_t best = 0;
        for (size_t p = 0; p < pal_->size(); ++p) {
            const int d = Dist(cr, cg, cb, (*pal_)[p]);
            if (d < bd) { bd = d; best = static_cast<uint8_t>(p); }
        }
        stamp_[k] = gen_;
        val_[k] = best;
        return best;
    }

private:
    const std::vector<Rgb>* pal_ = nullptr;
    std::vector<uint32_t> stamp_;
    std::vector<uint8_t> val_;
    uint32_t gen_ = 0;
};

// ------------------------------------------------------------------ GIF file

int BitsFor(size_t entries) {   // colour table bits (1..8) for this many entries
    int b = 1;
    while ((size_t{1} << b) < entries) ++b;
    return b;
}

// LZW as in the GIF specification (variable code size from minBits + 1 up to 12 bits, clear code when
// the table is full); the dictionary is the classic open-addressing hash of 'compress'.
void LzwEncode(const uint8_t* px, size_t n, int minBits, std::vector<uint8_t>& out) {
    constexpr int kHSize = 5003, kMaxCode = 4096;
    std::vector<int32_t> htab(kHSize, -1);
    std::vector<uint16_t> codes(kHSize, 0);
    const int clearCode = 1 << minBits, eoi = clearCode + 1;
    int bits = minBits + 1, maxcode = (1 << bits) - 1, next = clearCode + 2;
    bool clearFlag = false;
    uint32_t acc = 0;
    int accBits = 0;
    auto put = [&](int code) {
        acc |= static_cast<uint32_t>(code) << accBits;
        accBits += bits;
        while (accBits >= 8) {
            out.push_back(static_cast<uint8_t>(acc & 0xFF));
            acc >>= 8;
            accBits -= 8;
        }
        if (clearFlag) {
            bits = minBits + 1;
            maxcode = (1 << bits) - 1;
            clearFlag = false;
        } else if (next > maxcode) {
            ++bits;
            maxcode = bits == 12 ? kMaxCode : (1 << bits) - 1;
        }
    };
    put(clearCode);
    if (n == 0) {
        put(eoi);
        if (accBits) out.push_back(static_cast<uint8_t>(acc & 0xFF));
        return;
    }
    int ent = px[0];
    for (size_t i = 1; i < n; ++i) {
        const int c = px[i];
        const int32_t fcode = (c << 12) + ent;
        int h = (c << 4) ^ ent;
        bool found = false;
        if (htab[h] == fcode) {
            ent = codes[h];
            continue;
        }
        if (htab[h] >= 0) {
            const int disp = h == 0 ? 1 : kHSize - h;
            for (;;) {
                if ((h -= disp) < 0) h += kHSize;
                if (htab[h] == fcode) { ent = codes[h]; found = true; break; }
                if (htab[h] < 0) break;
            }
            if (found) continue;
        }
        put(ent);
        ent = c;
        if (next < kMaxCode) {
            codes[h] = static_cast<uint16_t>(next++);
            htab[h] = fcode;
        } else {
            std::fill(htab.begin(), htab.end(), -1);
            next = clearCode + 2;
            clearFlag = true;
            put(clearCode);
        }
    }
    put(ent);
    put(eoi);
    if (accBits) out.push_back(static_cast<uint8_t>(acc & 0xFF));
}

class GifFile {
public:
    ~GifFile() {
        if (f_) fclose(f_);
    }
    bool Open(const std::wstring& path, UINT32 w, UINT32 h, const std::vector<Rgb>* global, uint32_t loops) {
        if (_wfopen_s(&f_, path.c_str(), L"wb") != 0 || !f_) return false;
        Bytes("GIF89a", 6);
        U16(w);
        U16(h);
        if (global) {
            const int bits = BitsFor(global->size() + 1);   // + the transparent index
            Byte(static_cast<uint8_t>(0x80 | 0x70 | (bits - 1)));
            Byte(0);   // background colour
            Byte(0);   // pixel aspect
            Table(*global, bits);
        } else {
            Byte(0x70);
            Byte(0);
            Byte(0);
        }
        if (loops != 1) {   // NETSCAPE2.0: 0 = forever, otherwise repetitions after the first play
            Bytes("\x21\xFF\x0BNETSCAPE2.0\x03\x01", 16);
            U16(loops == 0 ? 0 : loops - 1);
            Byte(0);
        }
        return ok_;
    }
    // One frame: `idx` holds w*h palette indices of the rectangle at (x, y); `transparent` is the
    // index that leaves the previous frame visible.
    bool Frame(UINT32 x, UINT32 y, UINT32 w, UINT32 h, const std::vector<uint8_t>& idx, UINT32 delayCs, int transparent,
               const std::vector<Rgb>* local, size_t paletteSize) {
        Byte(0x21);
        Byte(0xF9);
        Byte(4);
        Byte(static_cast<uint8_t>((1 << 2) | (transparent >= 0 ? 1 : 0)));   // disposal 1: keep this frame under the next
        U16(std::min<UINT32>(delayCs, 65535));
        Byte(static_cast<uint8_t>(transparent >= 0 ? transparent : 0));
        Byte(0);
        Byte(0x2C);
        U16(x);
        U16(y);
        U16(w);
        U16(h);
        const int bits = BitsFor(paletteSize + 1);
        if (local) {
            Byte(static_cast<uint8_t>(0x80 | (bits - 1)));
            Table(*local, bits);
        } else {
            Byte(0);
        }
        const int minBits = std::max(2, bits);
        Byte(static_cast<uint8_t>(minBits));
        lzw_.clear();
        LzwEncode(idx.data(), idx.size(), minBits, lzw_);
        for (size_t off = 0; off < lzw_.size(); off += 255) {
            const size_t n = std::min<size_t>(255, lzw_.size() - off);
            Byte(static_cast<uint8_t>(n));
            Bytes(lzw_.data() + off, n);
        }
        Byte(0);
        return ok_;
    }
    bool Close() {
        Byte(0x3B);
        const bool closed = fclose(f_) == 0;
        f_ = nullptr;
        return ok_ && closed;
    }

private:
    void Bytes(const void* p, size_t n) { ok_ = ok_ && fwrite(p, 1, n, f_) == n; }
    void Byte(uint8_t b) { Bytes(&b, 1); }
    void U16(UINT32 v) {
        Byte(static_cast<uint8_t>(v & 0xFF));
        Byte(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    void Table(const std::vector<Rgb>& pal, int bits) {
        for (size_t i = 0; i < (size_t{1} << bits); ++i) {
            const Rgb c = i < pal.size() ? pal[i] : Rgb{};
            Byte(c.r);
            Byte(c.g);
            Byte(c.b);
        }
    }
    FILE* f_ = nullptr;
    bool ok_ = true;
    std::vector<uint8_t> lzw_;
};

// ------------------------------------------------------------------ frame encoder

constexpr int kBayer8[8][8] = {
    {0, 32, 8, 40, 2, 34, 10, 42},  {48, 16, 56, 24, 50, 18, 58, 26}, {12, 44, 4, 36, 14, 46, 6, 38},  {60, 28, 52, 20, 62, 30, 54, 22},
    {3, 35, 11, 43, 1, 33, 9, 41},  {51, 19, 59, 27, 49, 17, 57, 25}, {15, 47, 7, 39, 13, 45, 5, 37},  {63, 31, 55, 23, 61, 29, 53, 21},
};

// Turns RGB frames into GIF frames: palette mapping with dithering, transparency for what did not
// change, the changed rectangle only, and identical frames merged into the previous one's delay.
class FrameEncoder {
public:
    FrameEncoder(GifFile& file, const GifOptions& o, UINT32 w, UINT32 h) : file_(file), o_(o), w_(w), h_(h) {
        const size_t px = static_cast<size_t>(w) * h;
        canvas_.resize(px * 3);
        canvasSrc_.resize(px * 3);
        idx_.resize(px);
        if (o.dither == GifDither::FloydSteinberg) {
            err_.assign((w + 2) * 3, 0.0f);
            errNext_.assign((w + 2) * 3, 0.0f);
        }
    }

    // `pal` (at most 255 colours: one index is kept for transparency) stays valid until the next call.
    bool Add(const std::vector<uint8_t>& rgb, const std::vector<Rgb>& pal, bool localPalette, UINT32 delayCs) {
        mapper_.Reset(pal);
        const int T = static_cast<int>(pal.size());
        const bool first = !hasCanvas_;
        const int tol = static_cast<int>(o_.tolerance);
        const float spread = std::clamp(255.0f / std::cbrt(static_cast<float>(pal.size())), 4.0f, 128.0f);
        UINT32 minX = w_, minY = h_, maxX = 0, maxY = 0;
        const bool fs = o_.dither == GifDither::FloydSteinberg, ordered = o_.dither == GifDither::Ordered;
        if (fs) std::fill(err_.begin(), err_.end(), 0.0f);
        for (UINT32 y = 0; y < h_; ++y) {
            const bool rtl = fs && (y & 1);   // serpentine scan
            if (fs) std::fill(errNext_.begin(), errNext_.end(), 0.0f);
            for (UINT32 i = 0; i < w_; ++i) {
                const UINT32 x = rtl ? w_ - 1 - i : i;
                const size_t p = static_cast<size_t>(y) * w_ + x;
                const uint8_t* s = rgb.data() + p * 3;
                uint8_t* cs = canvasSrc_.data() + p * 3;
                if (!first && std::abs(s[0] - cs[0]) <= tol && std::abs(s[1] - cs[1]) <= tol && std::abs(s[2] - cs[2]) <= tol &&
                    (tol > 0 || (s[0] == cs[0] && s[1] == cs[1] && s[2] == cs[2]))) {
                    idx_[p] = static_cast<uint8_t>(T);   // unchanged: keep what is on screen
                    continue;
                }
                float v[3] = {static_cast<float>(s[0]), static_cast<float>(s[1]), static_cast<float>(s[2])};
                const size_t e = (x + 1) * 3;
                if (fs) {
                    for (int c = 0; c < 3; ++c) v[c] += err_[e + c];
                } else if (ordered) {
                    const float off = ((kBayer8[y & 7][x & 7] + 0.5f) / 64.0f - 0.5f) * spread;
                    for (float& c : v) c += off;
                }
                int q[3];
                for (int c = 0; c < 3; ++c) q[c] = std::clamp(static_cast<int>(std::lround(v[c])), 0, 255);
                const uint8_t k = mapper_.Nearest(q[0], q[1], q[2]);
                const Rgb col = pal[k];
                if (fs) {
                    const float d[3] = {q[0] - static_cast<float>(col.r), q[1] - static_cast<float>(col.g), q[2] - static_cast<float>(col.b)};
                    const size_t fwd = rtl ? e - 3 : e + 3, back = rtl ? e + 3 : e - 3;
                    for (int c = 0; c < 3; ++c) {
                        err_[fwd + c] += d[c] * (7.0f / 16);
                        errNext_[back + c] += d[c] * (3.0f / 16);
                        errNext_[e + c] += d[c] * (5.0f / 16);
                        errNext_[fwd + c] += d[c] * (1.0f / 16);
                    }
                }
                uint8_t* cv = canvas_.data() + p * 3;
                cs[0] = s[0];
                cs[1] = s[1];
                cs[2] = s[2];
                if (!first && cv[0] == col.r && cv[1] == col.g && cv[2] == col.b) {
                    idx_[p] = static_cast<uint8_t>(T);   // same colour as on screen already
                    continue;
                }
                cv[0] = col.r;
                cv[1] = col.g;
                cv[2] = col.b;
                idx_[p] = k;
                minX = std::min(minX, x);
                maxX = std::max(maxX, x);
                minY = std::min(minY, y);
                maxY = std::max(maxY, y);
            }
            if (fs) std::swap(err_, errNext_);
        }
        hasCanvas_ = true;
        ++framesIn_;
        if (minX > maxX) {   // nothing changed: the previous frame just stays longer
            if (pending_.valid) pending_.delay += delayCs;
            return true;
        }
        if (!Flush()) return false;
        Pending& pd = pending_;
        pd.valid = true;
        pd.x = minX;
        pd.y = minY;
        pd.w = maxX - minX + 1;
        pd.h = maxY - minY + 1;
        pd.delay = delayCs;
        pd.transparent = first ? -1 : T;
        pd.paletteSize = pal.size();
        pd.local = localPalette;
        if (localPalette) pd.pal = pal;
        pd.idx.resize(static_cast<size_t>(pd.w) * pd.h);
        for (UINT32 y = 0; y < pd.h; ++y)
            std::memcpy(pd.idx.data() + static_cast<size_t>(y) * pd.w, idx_.data() + static_cast<size_t>(pd.y + y) * w_ + pd.x, pd.w);
        return true;
    }

    bool Flush() {
        if (!pending_.valid) return true;
        pending_.valid = false;
        ++framesOut_;
        return file_.Frame(pending_.x, pending_.y, pending_.w, pending_.h, pending_.idx, pending_.delay, pending_.transparent,
                           pending_.local ? &pending_.pal : nullptr, pending_.paletteSize);
    }

    uint32_t FramesOut() const { return framesOut_; }

private:
    struct Pending {
        bool valid = false, local = false;
        UINT32 x = 0, y = 0, w = 0, h = 0, delay = 0;
        int transparent = -1;
        size_t paletteSize = 0;
        std::vector<Rgb> pal;
        std::vector<uint8_t> idx;
    };
    GifFile& file_;
    const GifOptions o_;
    UINT32 w_, h_;
    std::vector<uint8_t> canvas_, canvasSrc_, idx_;
    std::vector<float> err_, errNext_;
    bool hasCanvas_ = false;
    Mapper mapper_;
    Pending pending_;
    uint32_t framesIn_ = 0, framesOut_ = 0;
};

std::wstring BaseOf(const std::wstring& path) {
    const size_t dot = path.find_last_of(L'.'), slash = path.find_last_of(L"\\/");
    return dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash) ? path.substr(0, dot) : path;
}

} // namespace

void GifOutputSize(uint32_t srcW, uint32_t srcH, uint32_t height, uint32_t& w, uint32_t& h) {
    if (!srcW || !srcH || height == 0 || height >= srcH) {
        w = srcW;
        h = srcH;
        return;
    }
    h = height;
    w = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(static_cast<double>(srcW) * height / srcH)));
}

uint32_t GifFrameCount(const GifOptions& o, double seconds) {
    if (seconds <= 0) return 0;
    const double step = (std::clamp<uint32_t>(o.speed, 25, 400) / 100.0) / std::clamp<double>(o.fps, 1.0, kGifMaxFps);
    uint32_t n = static_cast<uint32_t>(std::max(1.0, std::ceil(seconds / step - 1e-6)));
    if (o.maxFrames) n = std::min(n, o.maxFrames);
    return n;
}

VideoProbe ProbeVideo(const std::wstring& path) {
    VideoProbe p;
    VideoSource v;
    if (!v.Open(path, p.error)) return p;
    p.ok = true;
    p.width = v.Format().cropW;
    p.height = v.Format().cropH;
    p.duration = v.Duration();
    p.fps = v.Fps();
    p.hdr = v.Format().hdr;
    return p;
}

ExportResult ExportGif(const ExportRequest& req, std::atomic<float>* progress) {
    ExportResult r;
    auto fail = [&](const std::wstring& msg) {
        r.ok = false;
        r.error = msg;
        return r;
    };
    if (progress) *progress = 0;
    GifOptions o = req.gif;
    o.fps = std::clamp<double>(o.fps, 1.0, kGifMaxFps);
    o.speed = std::clamp<uint32_t>(o.speed, 25, 400);
    o.colors = std::clamp<uint32_t>(o.colors, 2, 256);
    o.tolerance = std::min<uint32_t>(o.tolerance, 48);

    VideoSource src;
    std::wstring err;
    if (!src.Open(req.input, err)) return fail(err);
    const FrameFormat& f0 = src.Format();
    UINT32 ow = 0, oh = 0;
    GifOutputSize(f0.cropW, f0.cropH, o.height, ow, oh);
    if (ow > 65535 || oh > 65535) return fail(trw(L"El GIF no puede superar 65535 píxeles por lado.", L"A GIF cannot exceed 65535 pixels per side."));

    // where the video starts (its first timestamp; seeking uses the same clock)
    ComPtr<IMFSample> s;
    LONGLONG ts = 0;
    HRESULT hr = S_OK;
    if (!src.Next(s, ts, hr)) return fail(trw(L"No se pudo leer ningún fotograma del vídeo. ", L"Could not read any video frame. ") + HexHr(hr));
    const LONGLONG origin = ts;
    s.Reset();

    const double start = std::max(0.0, req.gifStart);
    const double duration = src.Duration();
    if (duration > 0 && start >= duration) return fail(trw(L"El inicio está después del final del vídeo.", L"The start is after the end of the video."));
    double end = duration > 0 ? duration : 1e12;
    if (req.gifLength > 0) end = std::min(end, start + req.gifLength);
    const double step = (o.speed / 100.0) / o.fps;   // seconds of video per GIF frame
    const uint32_t limit = o.maxFrames ? o.maxFrames : UINT32_MAX;
    const uint32_t expected = std::min(limit, duration > 0 || req.gifLength > 0 ? GifFrameCount(o, end - start) : limit);
    const size_t visible = std::min<size_t>(o.colors, 255);   // one index stays free for transparency
    auto delay = [&](uint32_t k) {                            // 1/100 s, without drift
        return static_cast<UINT32>(std::lround((k + 1) * 100.0 / o.fps) - std::lround(k * 100.0 / o.fps));
    };

    Converter conv;
    std::vector<uint8_t> rgb;
    // Calls `fn(rgb, k)` for GIF frame k = 0, 1, 2… (the video frame shown at start + k * step).
    auto walk = [&](const std::function<bool(const std::vector<uint8_t>&, uint32_t)>& fn, float p0, float p1) -> bool {
        if (!src.Seek(origin + static_cast<LONGLONG>(start * kTicks))) {
            err = trw(L"No se pudo buscar en el vídeo.", L"Could not seek in the video.");
            return false;
        }
        ComPtr<IMFSample> prev, cur;
        LONGLONG prevTs = 0, curTs = 0;
        bool converted = false;
        LONGLONG endT = origin + static_cast<LONGLONG>(end * kTicks);
        uint32_t k = 0;
        auto target = [&](uint32_t i) { return origin + static_cast<LONGLONG>(std::llround((start + i * step) * kTicks)); };
        auto emit = [&]() -> bool {
            if (!converted) {
                if (!conv.Convert(prev.Get(), src.Format(), ow, oh, rgb)) {
                    err = trw(L"No se pudo leer un fotograma decodificado.", L"Could not read a decoded frame.");
                    return false;
                }
                converted = true;
            }
            if (!fn(rgb, k)) return false;
            ++k;
            if (progress) {
                const float t = expected != UINT32_MAX && expected ? static_cast<float>(k) / expected
                                : duration > 0 ? static_cast<float>((target(k) - origin) / kTicks / duration) : 0.0f;
                *progress = p0 + (p1 - p0) * std::clamp(t, 0.0f, 1.0f);
            }
            return true;
        };
        HRESULT h = S_OK;
        while (k < limit && target(k) < endT && src.Next(cur, curTs, h)) {
            // the previous frame is on screen from prevTs until this one
            while (prev && curTs > target(k) && k < limit && target(k) < endT)
                if (!emit()) return false;
            prev = cur;
            prevTs = curTs;
            converted = false;
        }
        if (FAILED(h)) {
            err = trw(L"Error al decodificar el vídeo. ", L"Error decoding the video. ") + HexHr(h);
            return false;
        }
        if (prev) {   // the last frame lasts one frame of the video
            LONGLONG dur = 0;
            if (FAILED(prev->GetSampleDuration(&dur)) || dur <= 0) dur = static_cast<LONGLONG>(kTicks / (src.Fps() > 0 ? src.Fps() : 30));
            endT = std::min(endT, prevTs + dur);
            while (k < limit && target(k) < endT)
                if (!emit()) return false;
        }
        if (k == 0) {
            err = trw(L"No hay fotogramas en ese tramo del vídeo.", L"There are no frames in that part of the video.");
            return false;
        }
        return true;
    };

    std::vector<Rgb> globalPal;
    Histogram hist;
    const bool perFrame = o.palette == GifPalette::PerFrame;
    if (!perFrame) {   // first pass: the colours of every frame
        if (!walk([&](const std::vector<uint8_t>& px, uint32_t) { hist.Add(px.data(), px.size() / 3); return true; }, 0.0f, 0.35f))
            return fail(err);
        globalPal = BuildPalette(hist, visible, 4);
    }

    const std::wstring path = BaseOf(req.input) + L".gif";
    GifFile file;
    if (!file.Open(path, ow, oh, perFrame ? nullptr : &globalPal, o.loops))
        return fail(std::wstring(trw(L"No se pudo crear ", L"Could not create ")) + path);
    FrameEncoder enc(file, o, ow, oh);
    std::vector<Rgb> framePal;
    uint32_t frames = 0;
    const bool ok = walk(
        [&](const std::vector<uint8_t>& px, uint32_t k) {
            const std::vector<Rgb>* pal = &globalPal;
            if (perFrame) {
                hist.Clear();
                hist.Add(px.data(), px.size() / 3);
                framePal = BuildPalette(hist, visible, 1);
                pal = &framePal;
            }
            frames = k + 1;
            if (!enc.Add(px, *pal, perFrame, delay(k))) {
                err = trw(L"Error al escribir el GIF.", L"Error writing the GIF.");
                return false;
            }
            return true;
        },
        perFrame ? 0.0f : 0.35f, 1.0f);
    if (!ok) return fail(err);
    if (!enc.Flush() || !file.Close()) return fail(std::wstring(trw(L"Error al escribir ", L"Error writing ")) + path);

    WIN32_FILE_ATTRIBUTE_DATA fa{};
    double mb = 0;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa))
        mb = ((static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow) / (1024.0 * 1024.0);
    wchar_t note[256];
    swprintf_s(note, L"GIF %u×%u · %u %s (%u %s) · %s fps · %zu %s%s · %.1f MB", ow, oh, frames, trw(L"fotogramas", L"frames"),
               enc.FramesOut(), trw(L"distintos", L"distinct"), FromUtf8(RateText(o.fps)).c_str(), perFrame ? visible : globalPal.size(),
               trw(L"colores", L"colours"), perFrame ? trw(L" por fotograma", L" per frame") : L"", mb);
    r.note = note;
    if (f0.hdr) r.note += trw(L" · HDR convertido a SDR", L" · HDR tone-mapped to SDR");
    r.files.push_back(path);
    r.ok = true;
    if (progress) *progress = 1;
    return r;
}
