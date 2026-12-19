#include "media_types.h"

#include "audio.h"

#include <mferror.h>
#include <mftransform.h>

#include <cstdio>

using Microsoft::WRL::ComPtr;

AudioOut AudioOutFor(AudioCodec c) {
    return c == AudioCodec::FLAC ? AudioOut::FLAC : c == AudioCodec::ALAC ? AudioOut::ALAC : c == AudioCodec::AC3 ? AudioOut::AC3 : AudioOut::AAC;
}

AudioOut AudioOutFor(AudioFileFormat f) {
    switch (f) {
        case AudioFileFormat::M4A_ALAC: return AudioOut::ALAC;
        case AudioFileFormat::FLAC: return AudioOut::FLAC;
        case AudioFileFormat::WAV: return AudioOut::PCM;
        case AudioFileFormat::MP3: return AudioOut::MP3;
        case AudioFileFormat::AC3: return AudioOut::AC3;
        default: return AudioOut::AAC;
    }
}

const GUID& ContainerGuid(AudioFileFormat f) {
    switch (f) {
        case AudioFileFormat::FLAC: return MFTranscodeContainerType_FLAC;
        case AudioFileFormat::WAV: return MFTranscodeContainerType_WAVE;
        case AudioFileFormat::MP3: return MFTranscodeContainerType_MP3;
        default: return MFTranscodeContainerType_MPEG4;
    }
}

const GUID& ContainerGuid(Container c) {
    switch (c) {
        case Container::FragmentedMP4: return MFTranscodeContainerType_FMPEG4;
        case Container::MPEGPS: return MFTranscodeContainerType_MPEG2;
        default: return MFTranscodeContainerType_MPEG4;
    }
}

ComPtr<IMFMediaType> PcmType(UINT32 ch, UINT32 rate) {
    ComPtr<IMFMediaType> t;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
    t->SetUINT32(MF_MT_AUDIO_CHANNEL_MASK, ChannelMask(ch));
    t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, ch * 2);
    t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * ch * 2);
    t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    return t;
}

namespace {

// The MP3 encoder (ACM wrapper MFT) wants its output type set first and is picky about it: take the
// one it offers for this rate / channel count at the highest bitrate up to 320 kbit/s.
ComPtr<IMFMediaType> Mp3TypeFromEncoder(UINT32 ch, UINT32 rate) {
    MFT_REGISTER_TYPE_INFO out{MFMediaType_Audio, MFAudioFormat_MP3};
    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    ComPtr<IMFMediaType> best;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_AUDIO_ENCODER, MFT_ENUM_FLAG_ALL, nullptr, &out, &acts, &count))) return best;
    for (UINT32 i = 0; i < count && !best; ++i) {
        ComPtr<IMFTransform> mft;
        if (SUCCEEDED(acts[i]->ActivateObject(IID_PPV_ARGS(&mft)))) {
            UINT32 bestRate = 0;
            for (DWORD k = 0;; ++k) {
                ComPtr<IMFMediaType> t;
                if (FAILED(mft->GetOutputAvailableType(0, k, &t))) break;
                UINT32 bps = 0, sr = 0, n = 0;
                t->GetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bps);
                t->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                t->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &n);
                if (sr == rate && n == ch && bps > bestRate && bps <= 40000) {
                    bestRate = bps;
                    best = t;
                }
            }
        }
        acts[i]->ShutdownObject();
    }
    for (UINT32 i = 0; i < count; ++i) acts[i]->Release();
    CoTaskMemFree(acts);
    return best;
}

} // namespace

ComPtr<IMFMediaType> EncodedAudioType(AudioOut out, UINT32 ch, UINT32 aacKbps, UINT32 rate) {
    if (out == AudioOut::PCM) return PcmType(ch, rate);
    if (out == AudioOut::MP3) return Mp3TypeFromEncoder(ch, rate);
    ComPtr<IMFMediaType> t;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    t->SetUINT32(MF_MT_AUDIO_CHANNEL_MASK, ChannelMask(ch));
    switch (out) {
        case AudioOut::FLAC: t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_FLAC); break;
        case AudioOut::ALAC: t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_ALAC); break;
        case AudioOut::AC3:   // `aacKbps` carries the AC-3 bitrate; one frame = 1536 samples
            t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Dolby_AC3);
            t->DeleteItem(MF_MT_AUDIO_BITS_PER_SAMPLE);
            t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, aacKbps * 1000 / 8);
            t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, static_cast<UINT32>(static_cast<uint64_t>(aacKbps) * 1000 / 8 * 1536 / rate));
            break;
        default:
            t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
            // Windows' AAC encoder offers 96-320 kbit/s, but not 160 for multichannel (measured: the
            // stream is refused and the recording loses its audio), so use the next rate up there.
            if (ch > 2 && aacKbps == 160) aacKbps = 192;
            t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, aacKbps * 1000 / 8);
            break;
    }
    return t;
}

HRESULT CreateWriter(const std::wstring& path, const GUID& container, ComPtr<IMFSinkWriter>& writer, bool faststart) {
    ComPtr<IMFAttributes> attr;
    MFCreateAttributes(&attr, 3);
    attr->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    attr->SetGUID(MF_TRANSCODE_CONTAINERTYPE, container);
    // Faststart: the MP4 index goes in front of the media data (what "Optimize for web" does in other tools).
    if (faststart && container == MFTranscodeContainerType_MPEG4)
        attr->SetUINT32(MF_MPEG4SINK_MOOV_BEFORE_MDAT, TRUE);
    return MFCreateSinkWriterFromURL(path.c_str(), nullptr, attr.Get(), &writer);
}

std::wstring HexHr(HRESULT hr) {
    wchar_t buf[16];
    swprintf(buf, 16, L"0x%08X", static_cast<unsigned>(hr));
    return buf;
}
