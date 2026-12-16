#include "annexb.h"

namespace {

size_t NextStart(const uint8_t* d, size_t n, size_t from) {
    for (size_t k = from; k + 3 <= n; ++k)
        if (d[k] == 0 && d[k + 1] == 0 && d[k + 2] == 1) return k;
    return n;
}

// Calls `fn(nal, nalEnd)` for every NAL unit (without its start code); stops when it returns false.
template <typename Fn>
void ForEachNal(const uint8_t* d, size_t n, Fn fn) {
    size_t i = NextStart(d, n, 0);
    while (i < n) {
        const size_t payload = i + 3;
        if (payload >= n) break;
        const size_t end = NextStart(d, n, payload);
        size_t trimmed = end;
        while (trimmed > payload && d[trimmed - 1] == 0) --trimmed;   // the next 4-byte start code's leading zero
        if (!fn(payload, trimmed)) break;
        i = end;
    }
}

}  // namespace

std::vector<uint8_t> ExtractParameterSets(const uint8_t* d, size_t n, VideoCodec codec) {
    std::vector<uint8_t> out;
    ForEachNal(d, n, [&](size_t payload, size_t end) {
        const uint8_t h = d[payload];
        bool keep = false, vcl = false;
        if (codec == VideoCodec::H264) {
            const int t = h & 0x1F;
            keep = t == 7 || t == 8;
            vcl = t >= 1 && t <= 5;
        } else {
            const int t = (h >> 1) & 0x3F;
            keep = t == 32 || t == 33 || t == 34;
            vcl = t <= 31;
        }
        if (vcl) return false;
        if (keep) {
            static const uint8_t sc[4] = {0, 0, 0, 1};
            out.insert(out.end(), sc, sc + 4);
            out.insert(out.end(), d + payload, d + end);
        }
        return true;
    });
    return out;
}

bool IsRandomAccess(const uint8_t* d, size_t n, VideoCodec codec) {
    bool key = false;
    ForEachNal(d, n, [&](size_t payload, size_t) {
        const uint8_t h = d[payload];
        if (codec == VideoCodec::H264) {
            const int t = h & 0x1F;
            if (t == 5) key = true;
            return !(t >= 1 && t <= 5);   // the first picture decides
        }
        const int t = (h >> 1) & 0x3F;
        if (t >= 16 && t <= 21) key = true;   // BLA, IDR, CRA
        return t > 31;
    });
    return key;
}
