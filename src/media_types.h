// Media Foundation helpers shared by the recorder and the export tool: audio media types for each
// output codec, container types and sink writer creation.
#pragma once

#include "config.h"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <string>

// AC3: a compressed Dolby Digital stream that OpenRec encodes itself (Ac3Encoder) and the sink
// writer only muxes (same input and output type).
enum class AudioOut { AAC, FLAC, ALAC, PCM, MP3, AC3 };

AudioOut AudioOutFor(AudioCodec c);
AudioOut AudioOutFor(AudioFileFormat f);
const GUID& ContainerGuid(AudioFileFormat f);
const GUID& ContainerGuid(Container c);

// 16-bit integer PCM.
Microsoft::WRL::ComPtr<IMFMediaType> PcmType(UINT32 channels, UINT32 rate = 48000);
// Encoded audio for a sink writer stream (PCM input of the same channels / rate). For MP3 the type
// comes from the MP3 encoder itself (320 kbit/s); null when the encoder cannot do it.
Microsoft::WRL::ComPtr<IMFMediaType> EncodedAudioType(AudioOut out, UINT32 channels, UINT32 aacKbps, UINT32 rate = 48000);

// faststart: plain MP4 only, the index (moov) is written before the media data.
HRESULT CreateWriter(const std::wstring& path, const GUID& container, Microsoft::WRL::ComPtr<IMFSinkWriter>& writer, bool faststart = false);

std::wstring HexHr(HRESULT hr);

// Frame rate attribute (MF_MT_FRAME_RATE) for a rate that may have decimals: 59.94 -> 59940/1000.
inline void SetFrameRate(IMFAttributes* attrs, double fps) {
    UINT32 num = 0, den = 1;
    RateRatio(fps, num, den);
    MFSetAttributeRatio(attrs, MF_MT_FRAME_RATE, num, den);
}
