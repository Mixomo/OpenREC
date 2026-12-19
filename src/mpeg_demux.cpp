#include "i18n.h"
#include "mpeg_demux.h"

#include "annexb.h"

#include <algorithm>

namespace {

constexpr size_t kTsPacket = 188;

int64_t ReadPts(const uint8_t* b) {
    return (static_cast<int64_t>(b[0] & 0x0E) << 29) | (static_cast<int64_t>(b[1]) << 22) | (static_cast<int64_t>(b[2] & 0xFE) << 14) |
           (static_cast<int64_t>(b[3]) << 7) | (b[4] >> 1);
}

// Splits a whole MPEG-2 PES packet (starting at 00 00 01 id) into payload and PTS.
bool ParsePes(const uint8_t* p, size_t n, std::vector<uint8_t>& payload, int64_t& pts) {
    if (n < 9) return false;
    const size_t hdr = 9 + p[8];
    if (hdr > n) return false;
    pts = (p[7] & 0x80) && n >= 14 ? ReadPts(p + 9) : -1;
    payload.assign(p + hdr, p + n);
    return true;
}

// TS packet payload (after the header and any adaptation field); nullptr when it has none.
const uint8_t* TsPayload(const uint8_t* p, size_t& len) {
    const int afc = (p[3] >> 4) & 3;
    size_t off = 4;
    if (afc == 2 || afc == 0) return nullptr;
    if (afc == 3) off += 1 + p[4];
    if (off >= kTsPacket) return nullptr;
    len = kTsPacket - off;
    return p + off;
}

// Codec from the first access unit: an HEVC VPS/SPS NAL header or an H.264 SPS.
bool GuessCodec(const std::vector<uint8_t>& d, VideoCodec& codec) {
    for (size_t i = 0; i + 4 < d.size(); ++i) {
        if (d[i] != 0 || d[i + 1] != 0 || d[i + 2] != 1) continue;
        const uint8_t h = d[i + 3];
        if ((h == 0x40 || h == 0x42) && d[i + 4] == 0x01) { codec = VideoCodec::HEVC; return true; }   // VPS / SPS
        if ((h & 0x1F) == 7) { codec = VideoCodec::H264; return true; }
    }
    return false;
}

}  // namespace

MpegVideoReader::~MpegVideoReader() {
    if (file_) fclose(file_);
}

bool MpegVideoReader::Open(const std::wstring& path, std::wstring& error) {
    if (_wfopen_s(&file_, path.c_str(), L"rb") != 0 || !file_) {
        error = trw(L"No se pudo abrir el archivo.", L"Could not open the file.");
        return false;
    }
    uint8_t head[kTsPacket + 1] = {};
    const size_t got = fread(head, 1, sizeof head, file_);
    fseek(file_, 0, SEEK_SET);
    if (got == sizeof head && head[0] == 0x47 && head[kTsPacket] == 0x47) {
        ts_ = true;
        if (!FindTsVideoPid()) {
            error = trw(L"No se encontró vídeo H.264 o HEVC en el MPEG-TS.", L"No H.264 or HEVC video found in the MPEG-TS.");
            return false;
        }
        fseek(file_, 0, SEEK_SET);
        return true;
    }
    if (got >= 4 && head[0] == 0 && head[1] == 0 && head[2] == 1 && head[3] == 0xBA) return true;   // Program Stream
    error = trw(L"El archivo no es MPEG-2 (PS ni TS).", L"The file is not MPEG-2 (neither PS nor TS).");
    return false;
}

bool MpegVideoReader::FindTsVideoPid() {
    uint8_t p[kTsPacket];
    uint16_t pmtPid = 0x1FFF;
    for (int n = 0; n < 20000 && videoPid_ == 0x1FFF && fread(p, 1, kTsPacket, file_) == kTsPacket; ++n) {
        if (p[0] != 0x47 || !(p[1] & 0x40)) continue;
        const uint16_t pid = static_cast<uint16_t>(((p[1] & 0x1F) << 8) | p[2]);
        size_t len = 0;
        const uint8_t* pl = TsPayload(p, len);
        if (!pl || len < 1 || 1 + size_t{pl[0]} + 12 > len) continue;
        const uint8_t* s = pl + 1 + pl[0];
        const size_t avail = len - 1 - pl[0];
        const size_t end = std::min<size_t>(3 + (((s[1] & 0x0F) << 8) | s[2]), avail);   // section end
        if (end < 12) continue;
        const size_t crcAt = end - 4;
        if (pid == 0 && s[0] == 0x00) {   // PAT: the first program's PMT
            for (size_t i = 8; i + 4 <= crcAt; i += 4)
                if (((s[i] << 8) | s[i + 1]) != 0) { pmtPid = static_cast<uint16_t>(((s[i + 2] & 0x1F) << 8) | s[i + 3]); break; }
        } else if (pid == pmtPid && s[0] == 0x02) {   // PMT: the first H.264 / HEVC stream
            for (size_t i = 12 + (((s[10] & 0x0F) << 8) | s[11]); i + 5 <= crcAt;) {
                const uint8_t type = s[i];
                if (type == 0x1B || type == 0x24) {
                    videoPid_ = static_cast<uint16_t>(((s[i + 1] & 0x1F) << 8) | s[i + 2]);
                    codec_ = type == 0x1B ? VideoCodec::H264 : VideoCodec::HEVC;
                    codecKnown_ = true;
                    break;
                }
                i += 5 + (((s[i + 3] & 0x0F) << 8) | s[i + 4]);
            }
        }
    }
    return videoPid_ != 0x1FFF;
}

bool MpegVideoReader::NextPesPs(std::vector<uint8_t>& payload, int64_t& pts) {
    uint8_t h[6];
    for (;;) {
        // find the next start code 00 00 01 xx
        int c, zeros = 0;
        for (;;) {
            if ((c = fgetc(file_)) == EOF) return false;
            if (c == 0) { ++zeros; continue; }
            if (c == 1 && zeros >= 2) break;
            zeros = 0;
        }
        const int id = fgetc(file_);
        if (id == EOF || id == 0xB9) return false;   // end of the program stream
        if (id == 0xBA) {                              // pack header: 10 bytes + stuffing (MPEG-2)
            uint8_t ph[10];
            if (fread(ph, 1, 10, file_) != 10) return false;
            fseek(file_, ph[9] & 7, SEEK_CUR);
            continue;
        }
        if (fread(h, 1, 2, file_) != 2) return false;
        const size_t len = (size_t{h[0]} << 8) | h[1];
        if (id != 0xE0) {                              // system header, PSM, audio, padding...
            fseek(file_, static_cast<long>(len), SEEK_CUR);
            continue;
        }
        std::vector<uint8_t> pes(6 + len);
        pes[0] = 0; pes[1] = 0; pes[2] = 1; pes[3] = 0xE0; pes[4] = h[0]; pes[5] = h[1];
        if (fread(pes.data() + 6, 1, len, file_) != len) return false;
        if (ParsePes(pes.data(), pes.size(), payload, pts)) return true;
    }
}

bool MpegVideoReader::NextPesTs(std::vector<uint8_t>& payload, int64_t& pts) {
    uint8_t p[kTsPacket];
    for (;;) {
        const bool eof = fread(p, 1, kTsPacket, file_) != kTsPacket;
        const bool start = !eof && p[0] == 0x47 && (p[1] & 0x40);
        const bool ours = !eof && p[0] == 0x47 && (((p[1] & 0x1F) << 8) | p[2]) == videoPid_;
        if (eof || (ours && start)) {
            // the PES assembled so far is complete
            bool done = false;
            if (tsHavePes_ && tsPes_.size() >= 6) done = ParsePes(tsPes_.data(), tsPes_.size(), payload, pts);
            tsHavePes_ = false;
            if (!eof) {
                size_t len = 0;
                if (const uint8_t* pl = TsPayload(p, len)) {
                    tsPes_.assign(pl, pl + len);
                    tsHavePes_ = true;
                }
            }
            if (done) return true;
            if (eof) return false;
            continue;
        }
        if (!ours || !tsHavePes_) continue;
        size_t len = 0;
        if (const uint8_t* pl = TsPayload(p, len)) tsPes_.insert(tsPes_.end(), pl, pl + len);
    }
}

bool MpegVideoReader::NextPes(std::vector<uint8_t>& payload, int64_t& pts) {
    return ts_ ? NextPesTs(payload, pts) : NextPesPs(payload, pts);
}

bool MpegVideoReader::Next(MpegVideoFrame& frame) {
    // An access unit starts at a PES with a PTS and runs until the next one.
    std::vector<uint8_t> payload;
    int64_t pts = -1;
    auto emit = [&] {
        if (!codecKnown_) codecKnown_ = GuessCodec(au_, codec_);
        if (firstPts_ < 0) firstPts_ = auPts_;
        lastPts_ = auPts_;
        frame.data.swap(au_);
        au_.clear();
        frame.time = (auPts_ - firstPts_) * 1000 / 9;   // 90 kHz -> 100 ns
        frame.key = IsRandomAccess(frame.data.data(), frame.data.size(), codec_);
        haveAu_ = false;
    };
    for (;;) {
        if (!NextPes(payload, pts)) {   // end of file: the last access unit
            if (!haveAu_) return false;
            emit();
            return true;
        }
        if (haveAu_ && pts < 0) {       // continuation of the current access unit
            au_.insert(au_.end(), payload.begin(), payload.end());
            continue;
        }
        const bool had = haveAu_;
        if (had) emit();                // a PES with a PTS starts the next access unit
        au_.assign(payload.begin(), payload.end());
        auPts_ = pts >= 0 ? pts : lastPts_;
        haveAu_ = true;
        if (had) return true;
    }
}
