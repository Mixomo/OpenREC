// Writes src/openrec.ico: the OpenRec logo (same geometry as MakeAppIcon in controls.cpp: graphite
// disc, light ring at 40 %, record-red dot at 22 %) at 16-256 px. Sizes up to 64 px are 32-bit BMP
// entries, 96-256 px are PNG (encoded with WIC) to keep the file small.
//   cl /nologo /EHsc /std:c++20 tools\make_icon.cpp ole32.lib windowscodecs.lib
//   make_icon.exe src\openrec.ico
#define NOMINMAX
#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

static float Smooth(float d) { return std::clamp(0.5f - d, 0.0f, 1.0f); }

// Premultiplied-free BGRA pixels, top-down.
static std::vector<uint32_t> Render(int size) {
    std::vector<uint32_t> px(size * size);
    const float n = static_cast<float>(size), half = n * 0.5f, discR = half - 0.25f;
    const float ringR = n * 0.40f, ringW = std::max(1.0f, n * 0.075f), dotR = n * 0.22f;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const float fx = x + 0.5f, fy = y + 0.5f;
            const float d = std::sqrt((fx - half) * (fx - half) + (fy - half) * (fy - half));
            const float aDisc = Smooth(d - discR), aRing = Smooth(std::fabs(d - ringR) - ringW * 0.5f), aDot = Smooth(d - dotR);
            float r = 0.173f, g = 0.176f, b = 0.192f;
            r = r * (1 - aRing) + 0.80f * aRing;  g = g * (1 - aRing) + 0.81f * aRing;  b = b * (1 - aRing) + 0.84f * aRing;
            r = r * (1 - aDot) + 0.898f * aDot;   g = g * (1 - aDot) + 0.282f * aDot;   b = b * (1 - aDot) + 0.302f * aDot;
            auto c = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
            px[y * size + x] = (c(aDisc) << 24) | (c(r) << 16) | (c(g) << 8) | c(b);
        }
    return px;
}

static std::vector<uint8_t> Bmp(int size, const std::vector<uint32_t>& px) {
    BITMAPINFOHEADER bh{sizeof(bh), size, size * 2, 1, 32, BI_RGB};
    const int maskRow = ((size + 31) / 32) * 4;
    std::vector<uint8_t> out(sizeof(bh));
    memcpy(out.data(), &bh, sizeof(bh));
    for (int y = size - 1; y >= 0; --y)   // bottom-up
        out.insert(out.end(), reinterpret_cast<const uint8_t*>(&px[y * size]), reinterpret_cast<const uint8_t*>(&px[y * size + size]));
    out.resize(out.size() + maskRow * size, 0);   // AND mask: all opaque (alpha decides)
    return out;
}

static std::vector<uint8_t> Png(int size, const std::vector<uint32_t>& px) {
    std::vector<uint8_t> out;
    IWICImagingFactory* f = nullptr;
    IStream* st = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
    CreateStreamOnHGlobal(nullptr, TRUE, &st);
    f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    enc->Initialize(st, WICBitmapEncoderNoCache);
    enc->CreateNewFrame(&fr, nullptr);
    fr->Initialize(nullptr);
    fr->SetSize(size, size);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    fr->SetPixelFormat(&fmt);
    fr->WritePixels(size, size * 4, size * size * 4, reinterpret_cast<BYTE*>(const_cast<uint32_t*>(px.data())));
    fr->Commit();
    enc->Commit();
    STATSTG ss{};
    st->Stat(&ss, STATFLAG_NONAME);
    out.resize(static_cast<size_t>(ss.cbSize.QuadPart));
    LARGE_INTEGER zero{};
    st->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG got = 0;
    st->Read(out.data(), static_cast<ULONG>(out.size()), &got);
    fr->Release(); enc->Release(); st->Release(); f->Release();
    return out;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { fwprintf(stderr, L"usage: make_icon <out.ico>\n"); return 1; }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const int sizes[] = {16, 20, 24, 32, 40, 48, 64, 96, 128, 256};
    std::vector<std::vector<uint8_t>> images;
    for (int s : sizes) images.push_back(s <= 64 ? Bmp(s, Render(s)) : Png(s, Render(s)));
    const int count = static_cast<int>(std::size(sizes));
    std::vector<uint8_t> ico;
    auto put16 = [&](uint16_t v) { ico.push_back(v & 0xFF); ico.push_back(v >> 8); };
    auto put32 = [&](uint32_t v) { put16(v & 0xFFFF); put16(v >> 16); };
    put16(0); put16(1); put16(static_cast<uint16_t>(count));
    uint32_t offset = 6 + 16 * count;
    for (int i = 0; i < count; ++i) {
        ico.push_back(static_cast<uint8_t>(sizes[i] & 0xFF));   // 256 -> 0
        ico.push_back(static_cast<uint8_t>(sizes[i] & 0xFF));
        ico.push_back(0); ico.push_back(0);
        put16(1); put16(32);
        put32(static_cast<uint32_t>(images[i].size()));
        put32(offset);
        offset += static_cast<uint32_t>(images[i].size());
    }
    for (auto& im : images) ico.insert(ico.end(), im.begin(), im.end());
    FILE* fp = _wfopen(argv[1], L"wb");
    if (!fp) { fwprintf(stderr, L"cannot write %s\n", argv[1]); return 1; }
    fwrite(ico.data(), 1, ico.size(), fp);
    fclose(fp);
    wprintf(L"%s: %zu bytes, %d sizes\n", argv[1], ico.size(), count);
    return 0;
}
