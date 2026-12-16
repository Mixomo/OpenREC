// Dolby Digital (AC-3) encoding for recording and export: up to 5.1 channels, 32 / 44.1 / 48 kHz,
// 96-640 kbit/s. The frames go to a raw .ac3 elementary stream (what authoring tools, AV receivers and
// players read) or, one frame per sample, into an MP4 / MPEG-PS audio track. Two backends:
//   - Windows: the "Microsoft Dolby Digital Encoder MFT" that ships with Windows 10/11
//     (missing on N editions without the Media Feature Pack),
//   - Aften: the free (LGPL-2.1) AC-3 encoder, loaded from aften.dll next to OpenRec.exe.
// Windows is tried first; Aften is the fallback (or can be forced).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

enum class Ac3Backend { Auto, Windows, Aften };

class Ac3Encoder {
public:
    Ac3Encoder();
    ~Ac3Encoder();
    Ac3Encoder(const Ac3Encoder&) = delete;
    Ac3Encoder& operator=(const Ac3Encoder&) = delete;

    // channels 1..6 in WAVE order (L R C LFE BL BR); kbps 0 = default for the layout.
    bool Open(uint32_t channels, uint32_t rate, uint32_t kbps, Ac3Backend backend, std::wstring& error);
    // Interleaved 16-bit PCM; appends whole AC-3 frames to `out`.
    bool Encode(const int16_t* pcm, size_t frames, std::vector<uint8_t>& out);
    // Pads and encodes what is left, then appends the last frames.
    bool Finish(std::vector<uint8_t>& out);

    const wchar_t* BackendName() const;   // "Windows (Dolby Digital Encoder MFT)" / "Aften"
    uint32_t Kbps() const { return kbps_; }

    static uint32_t DefaultKbps(uint32_t channels);   // 192 mono/stereo, 448 for 5.1 ...
    static bool WindowsAvailable();
    static bool AftenAvailable();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
    uint32_t kbps_ = 0;
};

// Size in bytes of the AC-3 sync frame starting at `p` (from its header), or 0 when `avail` bytes do
// not hold a whole frame header or `p` is not at a sync word.
size_t Ac3FrameBytes(const uint8_t* p, size_t avail);

// 7.1 (WAVE order L R C LFE BL BR SL SR) -> 5.1 (L R C LFE Ls Rs): back and side summed at -3 dB.
void Downmix71To51(const int16_t* in, size_t frames, std::vector<int16_t>& out);
