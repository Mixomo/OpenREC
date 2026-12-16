#include "hevc_vui.h"

#include <algorithm>
#include <stdexcept>

namespace {

struct BitReader {
    const std::vector<uint8_t>& d;
    size_t pos = 0;   // bit index
    explicit BitReader(const std::vector<uint8_t>& data) : d(data) {}
    uint32_t u(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) {
            if (pos >= d.size() * 8) throw std::runtime_error("sps overrun");
            v = (v << 1) | ((d[pos >> 3] >> (7 - (pos & 7))) & 1);
            ++pos;
        }
        return v;
    }
    void skip(size_t n) {
        pos += n;
        if (pos > d.size() * 8) throw std::runtime_error("sps overrun");
    }
    uint32_t ue() {
        int zeros = 0;
        while (u(1) == 0)
            if (++zeros > 31) throw std::runtime_error("bad exp-golomb");
        return zeros ? ((1u << zeros) - 1 + u(zeros)) : 0;
    }
    void se() { ue(); }
};

struct BitWriter {
    std::vector<uint8_t> d;
    size_t pos = 0;
    void put(uint32_t v, int n) {
        for (int i = n - 1; i >= 0; --i) {
            if ((pos >> 3) >= d.size()) d.push_back(0);
            if ((v >> i) & 1) d[pos >> 3] |= static_cast<uint8_t>(0x80 >> (pos & 7));
            ++pos;
        }
    }
    void copy(const std::vector<uint8_t>& src, size_t from, size_t to) {
        for (size_t p = from; p < to; ++p) put((src[p >> 3] >> (7 - (p & 7))) & 1, 1);
    }
};

void ProfileTierLevel(BitReader& r, int maxSubLayersMinus1) {
    r.skip(88);   // general profile space/tier/idc, compatibility flags, constraint flags
    r.skip(8);    // general_level_idc
    std::vector<int> profile(maxSubLayersMinus1), level(maxSubLayersMinus1);
    for (int i = 0; i < maxSubLayersMinus1; ++i) {
        profile[i] = r.u(1);
        level[i] = r.u(1);
    }
    if (maxSubLayersMinus1 > 0)
        for (int i = maxSubLayersMinus1; i < 8; ++i) r.skip(2);
    for (int i = 0; i < maxSubLayersMinus1; ++i) {
        if (profile[i]) r.skip(88);
        if (level[i]) r.skip(8);
    }
}

void ScalingListData(BitReader& r) {
    for (int sizeId = 0; sizeId < 4; ++sizeId)
        for (int matrixId = 0; matrixId < 6; matrixId += sizeId == 3 ? 3 : 1) {
            if (!r.u(1)) {
                r.ue();   // scaling_list_pred_matrix_id_delta
            } else {
                const int coefNum = std::min(64, 1 << (4 + (sizeId << 1)));
                if (sizeId > 1) r.se();
                for (int i = 0; i < coefNum; ++i) r.se();
            }
        }
}

// Parses the SPS RBSP (after the 2-byte NAL header) up to vui_parameters_present_flag and returns
// that flag's bit position.
size_t FindVuiFlag(BitReader& r) {
    r.skip(4);                                   // sps_video_parameter_set_id
    const int maxSub = static_cast<int>(r.u(3)); // sps_max_sub_layers_minus1
    r.skip(1);                                   // sps_temporal_id_nesting_flag
    ProfileTierLevel(r, maxSub);
    r.ue();                                      // sps_seq_parameter_set_id
    if (r.ue() == 3) r.skip(1);                  // chroma_format_idc, separate_colour_plane_flag
    r.ue();
    r.ue();                                      // pic width / height
    if (r.u(1)) { r.ue(); r.ue(); r.ue(); r.ue(); }   // conformance window
    r.ue();
    r.ue();                                      // bit depths
    const uint32_t log2MaxPocLsb = r.ue() + 4;
    const bool subLayerOrdering = r.u(1);
    for (int i = subLayerOrdering ? 0 : maxSub; i <= maxSub; ++i) { r.ue(); r.ue(); r.ue(); }
    for (int i = 0; i < 6; ++i) r.ue();          // coding/transform block sizes and depths
    if (r.u(1) && r.u(1)) ScalingListData(r);    // scaling_list_enabled, sps_scaling_list_data_present
    r.skip(2);                                   // amp, sample_adaptive_offset
    if (r.u(1)) {                                // pcm_enabled_flag
        r.skip(8);
        r.ue();
        r.ue();
        r.skip(1);
    }
    const uint32_t numSets = r.ue();
    if (numSets > 64) throw std::runtime_error("bad rps count");
    std::vector<uint32_t> numDeltaPocs(numSets, 0);
    for (uint32_t i = 0; i < numSets; ++i) {
        const bool interPred = i != 0 && r.u(1);
        if (interPred) {
            r.skip(1);   // delta_rps_sign
            r.ue();      // abs_delta_rps_minus1
            uint32_t count = 0;
            for (uint32_t j = 0; j <= numDeltaPocs[i - 1]; ++j) {
                const bool used = r.u(1);
                const bool useDelta = used ? true : r.u(1) != 0;
                if (useDelta) ++count;
            }
            numDeltaPocs[i] = count;
        } else {
            const uint32_t neg = r.ue(), pos = r.ue();
            if (neg > 16 || pos > 16) throw std::runtime_error("bad rps");
            for (uint32_t j = 0; j < neg + pos; ++j) {
                r.ue();
                r.skip(1);
            }
            numDeltaPocs[i] = neg + pos;
        }
    }
    if (r.u(1)) {   // long_term_ref_pics_present_flag
        const uint32_t n = r.ue();
        for (uint32_t i = 0; i < n; ++i) {
            r.skip(log2MaxPocLsb);
            r.skip(1);
        }
    }
    r.skip(2);      // sps_temporal_mvp_enabled, strong_intra_smoothing_enabled
    return r.pos;
}

size_t StopBit(const std::vector<uint8_t>& rbsp) {
    size_t last = rbsp.size();
    while (last > 0 && rbsp[last - 1] == 0) --last;
    if (last == 0) throw std::runtime_error("no stop bit");
    const uint8_t b = rbsp[last - 1];
    int bit = 7;
    while (!((b >> (7 - bit)) & 1)) --bit;   // lowest set bit
    return (last - 1) * 8 + bit;
}

// Returns false if the SPS already carries colour information.
bool RewriteSps(const std::vector<uint8_t>& rbsp, const HevcColour& c, std::vector<uint8_t>& outRbsp) {
    BitReader r(rbsp);
    const size_t vuiFlagPos = FindVuiFlag(r);
    const size_t stop = StopBit(rbsp);
    BitWriter w;
    auto writeColour = [&](uint32_t videoFormat, uint32_t fullRange) {
        w.put(1, 1);              // video_signal_type_present_flag
        w.put(videoFormat, 3);
        w.put(fullRange, 1);
        w.put(1, 1);              // colour_description_present_flag
        w.put(c.primaries, 8);
        w.put(c.transfer, 8);
        w.put(c.matrix, 8);
    };
    if (!r.u(1)) {
        // No VUI: add a minimal one carrying only the colour description.
        w.copy(rbsp, 0, vuiFlagPos);
        w.put(1, 1);              // vui_parameters_present_flag
        w.put(0, 1);              // aspect_ratio_info_present_flag
        w.put(0, 1);              // overscan_info_present_flag
        writeColour(5, 0);        // video_format 5 = unspecified, limited range
        w.put(0, 1);              // chroma_loc_info_present_flag
        w.put(0, 3);              // neutral_chroma, field_seq, frame_field_info_present
        w.put(0, 1);              // default_display_window_flag
        w.put(0, 1);              // vui_timing_info_present_flag
        w.put(0, 1);              // bitstream_restriction_flag
        w.copy(rbsp, vuiFlagPos + 1, stop);
    } else {
        if (r.u(1) && r.u(8) == 255) r.skip(32);   // aspect ratio (+ extended SAR)
        if (r.u(1)) r.skip(1);                      // overscan
        const size_t vstPos = r.pos;
        if (r.u(1)) {
            const uint32_t videoFormat = r.u(3), fullRange = r.u(1);
            if (r.u(1)) return false;               // colour description already present
            w.copy(rbsp, 0, vstPos);
            writeColour(videoFormat, fullRange);
            w.copy(rbsp, r.pos, stop);
        } else {
            w.copy(rbsp, 0, vstPos);
            writeColour(5, 0);
            w.copy(rbsp, vstPos + 1, stop);
        }
    }
    w.put(1, 1);                                    // rbsp_stop_one_bit
    while (w.pos & 7) w.put(0, 1);
    outRbsp = std::move(w.d);
    return true;
}

std::vector<uint8_t> Unescape(const uint8_t* d, size_t n) {
    std::vector<uint8_t> o;
    o.reserve(n);
    int zeros = 0;
    for (size_t i = 0; i < n; ++i) {
        if (zeros >= 2 && d[i] == 3) {   // emulation_prevention_three_byte
            zeros = 0;
            continue;
        }
        o.push_back(d[i]);
        zeros = d[i] == 0 ? zeros + 1 : 0;
    }
    return o;
}

void Escape(const std::vector<uint8_t>& rbsp, std::vector<uint8_t>& out) {
    int zeros = 0;
    for (uint8_t b : rbsp) {
        if (zeros >= 2 && b <= 3) {
            out.push_back(3);
            zeros = 0;
        }
        out.push_back(b);
        zeros = b == 0 ? zeros + 1 : 0;
    }
}

} // namespace

bool PatchHevcColour(const uint8_t* d, size_t n, const HevcColour& colour, std::vector<uint8_t>& out) {
    auto nextStart = [&](size_t from) -> size_t {
        for (size_t k = from; k + 3 <= n; ++k)
            if (d[k] == 0 && d[k + 1] == 0 && d[k + 2] == 1) return k;
        return n;
    };
    bool changed = false;
    std::vector<uint8_t> result;
    result.reserve(n + 64);
    size_t copied = 0;
    for (size_t sc = nextStart(0); sc < n;) {
        const size_t payload = sc + 3;
        const size_t next = nextStart(payload);
        size_t end = next;
        while (end > payload && d[end - 1] == 0) --end;   // zero byte of the next 4-byte start code
        if (payload + 2 < end && ((d[payload] >> 1) & 0x3F) == 33) {
            try {
                const std::vector<uint8_t> rbsp = Unescape(d + payload + 2, end - payload - 2);
                std::vector<uint8_t> patched;
                if (RewriteSps(rbsp, colour, patched)) {
                    result.insert(result.end(), d + copied, d + payload + 2);   // up to and incl. NAL header
                    Escape(patched, result);
                    copied = end;
                    changed = true;
                }
            } catch (const std::exception&) {
                return false;   // unexpected SPS syntax: leave the stream untouched
            }
        }
        sc = next;
    }
    if (!changed) return false;
    result.insert(result.end(), d + copied, d + n);
    out = std::move(result);
    return true;
}
