#include "i18n.h"
#include "export.h"

#include "annexb.h"
#include "audio.h"
#include "gif.h"
#include "media_types.h"
#include "mpeg_demux.h"

#include <mferror.h>
#include <propvarutil.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>

using Microsoft::WRL::ComPtr;

namespace {

struct Output {
    ComPtr<IMFSinkWriter> writer;
    DWORD stream = 0;
    std::wstring file;
};

// AC-3 encoded by OpenRec's own Ac3Encoder: written as a raw .ac3 elementary stream (Media Foundation
// has no .ac3 sink) or, one frame per sample, into an audio track of a video file.
struct Ac3Out {
    std::unique_ptr<Ac3Encoder> enc;
    FILE* file = nullptr;
    std::wstring path;
    IMFSinkWriter* writer = nullptr;     // instead of `file`: the track of a video file
    DWORD stream = 0;
    UINT32 rate = 48000;
    uint64_t frames = 0;
    bool fold71 = false;                 // 7.1 source folded to 5.1
    std::vector<uint8_t> bytes;
    std::vector<int16_t> folded;
    ~Ac3Out() {
        if (file) fclose(file);
    }
    bool Flush() {
        if (file) {
            const bool ok = bytes.empty() || fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
            bytes.clear();
            return ok;
        }
        size_t off = 0;
        for (size_t fb; (fb = Ac3FrameBytes(bytes.data() + off, bytes.size() - off)) != 0 && off + fb <= bytes.size(); off += fb) {
            ComPtr<IMFMediaBuffer> buf;
            ComPtr<IMFSample> s;
            if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(fb), &buf)) || FAILED(MFCreateSample(&s))) return false;
            BYTE* dst = nullptr;
            buf->Lock(&dst, nullptr, nullptr);
            std::memcpy(dst, bytes.data() + off, fb);
            buf->Unlock();
            buf->SetCurrentLength(static_cast<DWORD>(fb));
            s->AddBuffer(buf.Get());
            const LONGLONG d = 1536LL * 10'000'000LL / rate;
            s->SetSampleTime(static_cast<LONGLONG>(frames++) * d);
            s->SetSampleDuration(d);
            if (FAILED(writer->WriteSample(stream, s.Get()))) return false;
        }
        bytes.erase(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(off));
        return true;
    }
};

// What happens to the samples of one stream of the source.
struct Route {
    DWORD source = 0;            // stream index in the reader
    UINT32 channels = 0;
    std::vector<Output> outs;    // one writer, or one per channel (split)
    std::unique_ptr<Ac3Out> ac3; // instead of `outs` for AC-3
    bool split = false;
    bool ended = false;
};

std::wstring BaseOf(const std::wstring& path) {
    const size_t dot = path.find_last_of(L'.'), slash = path.find_last_of(L"\\/");
    return dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash) ? path.substr(0, dot) : path;
}

std::wstring ExtOf(const std::wstring& path) {
    const std::wstring b = BaseOf(path);
    std::wstring e = path.substr(b.size());
    for (auto& c : e) c = static_cast<wchar_t>(towlower(c));
    return e;
}

// Copy of `src` holding only channel `ch` of interleaved 16-bit PCM.
ComPtr<IMFSample> MonoSample(IMFSample* src, UINT32 channels, UINT32 ch) {
    ComPtr<IMFMediaBuffer> in;
    if (FAILED(src->ConvertToContiguousBuffer(&in))) return nullptr;
    BYTE* data = nullptr;
    DWORD len = 0;
    if (FAILED(in->Lock(&data, nullptr, &len))) return nullptr;
    const DWORD frames = len / (2 * channels);
    ComPtr<IMFMediaBuffer> out;
    ComPtr<IMFSample> s;
    if (FAILED(MFCreateMemoryBuffer(frames * 2, &out)) || FAILED(MFCreateSample(&s))) {
        in->Unlock();
        return nullptr;
    }
    BYTE* dst = nullptr;
    out->Lock(&dst, nullptr, nullptr);
    const auto* pcm = reinterpret_cast<const int16_t*>(data);
    auto* mono = reinterpret_cast<int16_t*>(dst);
    for (DWORD f = 0; f < frames; ++f) mono[f] = pcm[f * channels + ch];
    out->Unlock();
    in->Unlock();
    out->SetCurrentLength(frames * 2);
    s->AddBuffer(out.Get());
    LONGLONG t = 0;
    if (SUCCEEDED(src->GetSampleTime(&t))) s->SetSampleTime(t);
    if (SUCCEEDED(src->GetSampleDuration(&t))) s->SetSampleDuration(t);
    return s;
}

std::wstring ChannelLabel(UINT32 channels, UINT32 c) {
    const char* n = (channels == 1 || channels == 2 || channels == 6 || channels == 8) ? ChannelName(channels, c) : nullptr;
    if (!n || !*n) return L"ch" + std::to_wstring(c + 1);
    std::wstring w;
    for (const char* p = n; *p; ++p) w += static_cast<wchar_t>(*p);
    return w;
}

} // namespace

ExportResult ExportMedia(const ExportRequest& req, std::atomic<float>* progress) {
    if (req.what == ExportWhat::Gif) return ExportGif(req, progress);
    ExportResult r;
    auto fail = [&](const std::wstring& msg, HRESULT hr) {
        r.ok = false;
        r.error = msg + (hr ? L" " + HexHr(hr) : L"");
        return r;
    };
    if (progress) *progress = 0;

    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(req.input.c_str(), nullptr, &reader);
    if (FAILED(hr)) return fail(trw(L"No se pudo abrir el archivo.", L"Could not open the file."), hr);

    LONGLONG duration = 0;
    PROPVARIANT var;
    PropVariantInit(&var);
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &var)))
        duration = static_cast<LONGLONG>(var.uhVal.QuadPart);
    PropVariantClear(&var);

    // the streams of the file
    std::vector<DWORD> audio;
    int video = -1;
    ComPtr<IMFMediaType> videoType;
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> t;
        if (FAILED(reader->GetNativeMediaType(i, 0, &t))) break;
        GUID major{};
        t->GetMajorType(&major);
        if (major == MFMediaType_Audio) audio.push_back(i);
        else if (major == MFMediaType_Video && video < 0) { video = static_cast<int>(i); videoType = t; }
    }
    // Windows' MPEG-4 source lists the tracks in reverse file order (measured: the first 'trak' is the last
    // stream) and its stream identifiers are just 1..n, so flip them back to the order every player shows.
    {
        std::wstring ext = ExtOf(req.input);
        for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
        if (ext == L".mp4" || ext == L".m4a" || ext == L".mov") std::reverse(audio.begin(), audio.end());
    }
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);

    const std::wstring base = BaseOf(req.input);
    std::vector<Route> routes;
    // MPEG-2 (PS / TS) input: the video access units come from our own reader
    std::unique_ptr<MpegVideoReader> tsVideo;
    MpegVideoFrame tsFirst;
    LONGLONG tsFrame = 166'667;   // frame duration (100 ns), from the stream's frame rate
    IMFSinkWriter* tsWriter = nullptr;
    DWORD tsStream = 0;

    // Asks the reader for 16-bit PCM from audio stream `si` (at most `maxCh` channels) and reports the
    // layout it delivers.
    auto decodePcm = [&](DWORD si, UINT32 maxCh, UINT32& ch, UINT32& rate) -> HRESULT {
        ComPtr<IMFMediaType> native, want, got;
        reader->GetNativeMediaType(si, 0, &native);
        ch = 2;
        rate = 48000;
        native->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
        native->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        ch = std::min(ch, maxCh);
        want = PcmType(ch, rate);
        HRESULT h = reader->SetCurrentMediaType(si, nullptr, want.Get());
        if (FAILED(h)) {   // some decoders choose the layout themselves
            MFCreateMediaType(&want);
            want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            h = reader->SetCurrentMediaType(si, nullptr, want.Get());
        }
        if (FAILED(h)) return h;
        reader->GetCurrentMediaType(si, &got);
        got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
        got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        reader->SetStreamSelection(si, TRUE);
        return S_OK;
    };
    // An AC-3 encoder for a PCM track of `ch` channels (7.1 folded to 5.1); adds the fold to the note.
    auto openAc3 = [&](UINT32 ch, UINT32 rate, std::unique_ptr<Ac3Out>& a, std::wstring& err) -> bool {
        a = std::make_unique<Ac3Out>();
        a->fold71 = ch == 8;
        a->rate = rate;
        const UINT32 ach = a->fold71 ? 6 : ch;
        if (ach > 6) {
            err = trw(L"AC-3 admite hasta 5.1 y esta pista tiene ", L"AC-3 holds up to 5.1 and this track has ") + std::to_wstring(ch) +
                  trw(L" canales.", L" channels.");
            return false;
        }
        a->enc = std::make_unique<Ac3Encoder>();
        if (!a->enc->Open(ach, rate, req.ac3Kbps, req.ac3Backend, err)) return false;
        if (r.note.empty()) r.note = std::wstring(L"AC-3: ") + a->enc->BackendName() + L", " + std::to_wstring(a->enc->Kbps()) + L" kbit/s";
        if (a->fold71 && r.note.find(L"7.1") == std::wstring::npos) r.note += trw(L" · 7.1 reducido a 5.1", L" · 7.1 folded to 5.1");
        return true;
    };

    if (req.what == ExportWhat::VideoOnly || req.what == ExportWhat::VideoWithAc3) {
        if (video < 0) return fail(trw(L"El archivo no tiene vídeo.", L"The file has no video."), 0);
        const std::wstring inExt = ExtOf(req.input);
        const bool ts = inExt == L".ts" || inExt == L".mpg" || inExt == L".mpeg" || inExt == L".m2ts" || inExt == L".mts";   // MPEG-2 PS / TS
        const bool withAc3 = req.what == ExportWhat::VideoWithAc3;
        if (withAc3 && audio.empty()) return fail(trw(L"El archivo no tiene audio.", L"The file has no audio."), 0);
        // Video only keeps the MPEG-2 container (Media Foundation writes a Program Stream); video + AC-3
        // always goes to MP4, where every track fits.
        const bool outTs = ts && !withAc3;
        Route rt;
        rt.source = static_cast<DWORD>(video);
        ComPtr<IMFMediaType> vt = videoType;
        if (ts) {
            // Windows' MPEG-2 source only gives the unframed elementary stream: read the access units
            // and their timestamps from the PS / TS packets instead (see mpeg_demux.h).
            tsVideo = std::make_unique<MpegVideoReader>();
            std::wstring err;
            if (!tsVideo->Open(req.input, err)) return fail(err, 0);
            if (!tsVideo->Next(tsFirst)) return fail(trw(L"El archivo MPEG-2 no tiene fotogramas de vídeo.", L"The MPEG-2 file has no video frames."), 0);
            const std::vector<uint8_t> ps = ExtractParameterSets(tsFirst.data.data(), tsFirst.data.size(), tsVideo->Codec());
            MFCreateMediaType(&vt);
            vt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            vt->SetGUID(MF_MT_SUBTYPE, tsVideo->Codec() == VideoCodec::H264 ? MFVideoFormat_H264 : MFVideoFormat_HEVC);
            for (const GUID& k : {MF_MT_FRAME_SIZE, MF_MT_FRAME_RATE, MF_MT_PIXEL_ASPECT_RATIO}) {
                UINT64 v = 0;
                if (SUCCEEDED(videoType->GetUINT64(k, &v))) vt->SetUINT64(k, v);
            }
            vt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            if (!ps.empty()) vt->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, ps.data(), static_cast<UINT32>(ps.size()));
            UINT32 num = 0, den = 0;
            if (SUCCEEDED(MFGetAttributeRatio(vt.Get(), MF_MT_FRAME_RATE, &num, &den)) && num) tsFrame = 10'000'000LL * den / num;
            rt.ended = true;   // fed from tsVideo, not from the reader
        }
        Output o;
        o.file = base + (withAc3 ? L"_ac3" : L"_video") + (outTs ? L".mpg" : L".mp4");   // Media Foundation's MPEG-2 sink writes a Program Stream
        hr = CreateWriter(o.file, outTs ? MFTranscodeContainerType_MPEG2 : MFTranscodeContainerType_MPEG4, o.writer);
        if (SUCCEEDED(hr)) hr = o.writer->AddStream(vt.Get(), &o.stream);
        if (SUCCEEDED(hr)) hr = o.writer->SetInputMediaType(o.stream, vt.Get(), nullptr);   // same type: copied, not re-encoded
        if (FAILED(hr)) return fail(trw(L"No se pudo crear el archivo de vídeo.", L"Could not create the video file."), hr);
        if (!ts) reader->SetStreamSelection(rt.source, TRUE);
        IMFSinkWriter* vw = o.writer.Get();
        tsWriter = vw;
        tsStream = o.stream;
        rt.outs.push_back(o);
        routes.push_back(std::move(rt));
        // every audio track, decoded and re-encoded to AC-3, in the same order
        const size_t tracks = withAc3 ? audio.size() : 0;
        for (size_t k = 0; k < tracks; ++k) {
            Route ar;
            ar.source = audio[k];
            UINT32 ch = 2, rate = 48000;
            if (FAILED(hr = decodePcm(ar.source, 8, ch, rate)))
                return fail(trw(L"No se puede decodificar una pista de audio.", L"An audio track cannot be decoded."), hr);
            ar.channels = ch;
            std::wstring err;
            if (!openAc3(ch, rate, ar.ac3, err)) return fail(err, 0);
            ComPtr<IMFMediaType> at = EncodedAudioType(AudioOut::AC3, ar.ac3->fold71 ? 6 : ch, ar.ac3->enc->Kbps(), rate);
            hr = vw->AddStream(at.Get(), &ar.ac3->stream);
            if (SUCCEEDED(hr)) hr = vw->SetInputMediaType(ar.ac3->stream, at.Get(), nullptr);
            if (FAILED(hr)) return fail(trw(L"El contenedor no acepta la pista AC-3.", L"The container does not accept the AC-3 track."), hr);
            ar.ac3->writer = vw;
            routes.push_back(std::move(ar));
        }
    } else {
        if (audio.empty()) return fail(trw(L"El archivo no tiene audio.", L"The file has no audio."), 0);
        const bool split = req.what == ExportWhat::AudioChannels;
        const bool ac3 = !split && req.format == AudioFileFormat::AC3;
        const AudioOut out = split || ac3 ? AudioOut::PCM : AudioOutFor(req.format);
        const std::wstring ext = split ? L".wav" : AudioFileExt(req.format);
        for (size_t k = 0; k < audio.size(); ++k) {
            const DWORD si = audio[k];
            // MP3: stereo at most (the decoder downmixes); AAC: 5.1 at most
            const UINT32 maxCh = out == AudioOut::MP3 ? 2 : out == AudioOut::AAC ? 6 : 8;
            UINT32 ch = 2, rate = 48000;
            if (FAILED(hr = decodePcm(si, maxCh, ch, rate)))
                return fail(trw(L"No se puede decodificar una pista de audio.", L"An audio track cannot be decoded."), hr);

            Route rt;
            rt.source = si;
            rt.channels = ch;
            rt.split = split;
            const std::wstring track = audio.size() > 1 ? L"_track" + std::to_wstring(k + 1) : L"";
            if (ac3) {
                std::unique_ptr<Ac3Out> a;
                std::wstring err;
                if (!openAc3(ch, rate, a, err)) return fail(err, 0);
                a->path = base + track + (audio.size() > 1 ? L"" : L"_audio") + ext;
                if (_wfopen_s(&a->file, a->path.c_str(), L"wb") != 0 || !a->file)
                    return fail(std::wstring(trw(L"No se pudo crear ", L"Could not create ")) + a->path, 0);
                rt.ac3 = std::move(a);
                routes.push_back(std::move(rt));
                continue;
            }
            const UINT32 files = split ? ch : 1;
            for (UINT32 c = 0; c < files; ++c) {
                Output o;
                const UINT32 och = split ? 1 : ch;
                o.file = base + track + (split ? L"_" + ChannelLabel(ch, c) : (audio.size() > 1 ? L"" : L"_audio")) + ext;
                ComPtr<IMFMediaType> enc = EncodedAudioType(out, och, req.aacKbps, rate), pcm = PcmType(och, rate);
                hr = enc ? S_OK : MF_E_INVALIDMEDIATYPE;
                if (SUCCEEDED(hr)) hr = CreateWriter(o.file, split ? MFTranscodeContainerType_WAVE : ContainerGuid(req.format), o.writer);
                if (SUCCEEDED(hr)) hr = o.writer->AddStream(enc.Get(), &o.stream);
                if (SUCCEEDED(hr)) hr = o.writer->SetInputMediaType(o.stream, pcm.Get(), nullptr);
                if (FAILED(hr))
                    return fail(std::wstring(trw(L"No se pudo crear ", L"Could not create ")) + o.file + L" (" + std::to_wstring(och) + L" ch, " +
                                    std::to_wstring(rate) + L" Hz)",
                                hr);
                rt.outs.push_back(o);
            }
            routes.push_back(std::move(rt));
        }
    }

    for (auto& rt : routes)
        for (auto& o : rt.outs)
            if (FAILED(hr = o.writer->BeginWriting())) return fail(trw(L"No se pudo empezar a escribir.", L"Could not start writing."), hr);

    // MPEG-2 video: copy every access unit with its own timestamp before the audio
    if (tsVideo) {
        MpegVideoFrame f = std::move(tsFirst);
        const LONGLONG start = f.time;
        bool more = true;
        while (more) {
            MpegVideoFrame next;
            more = tsVideo->Next(next);
            ComPtr<IMFMediaBuffer> buf;
            ComPtr<IMFSample> s;
            const DWORD n = static_cast<DWORD>(f.data.size());
            if (FAILED(hr = MFCreateMemoryBuffer(n, &buf)) || FAILED(hr = MFCreateSample(&s)))
                return fail(trw(L"Error al copiar el vídeo.", L"Error copying the video."), hr);
            BYTE* dst = nullptr;
            buf->Lock(&dst, nullptr, nullptr);
            std::memcpy(dst, f.data.data(), n);
            buf->Unlock();
            buf->SetCurrentLength(n);
            s->AddBuffer(buf.Get());
            s->SetSampleTime(f.time - start);
            s->SetSampleDuration(more && next.time > f.time ? next.time - f.time : tsFrame);
            s->SetUINT32(MFSampleExtension_CleanPoint, f.key ? TRUE : FALSE);
            if (FAILED(hr = tsWriter->WriteSample(tsStream, s.Get()))) return fail(trw(L"Error al escribir.", L"Error writing."), hr);
            if (more) f = std::move(next);
        }
    }

    // copy / decode everything
    size_t ended = 0;
    for (const auto& rt : routes) ended += rt.ended ? 1 : 0;
    LONGLONG first = -1;
    while (ended < routes.size()) {
        DWORD si = 0, flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> s;
        hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM), 0, &si, &flags, &ts, &s);
        if (FAILED(hr)) return fail(trw(L"Error al leer el archivo.", L"Error reading the file."), hr);
        auto it = std::find_if(routes.begin(), routes.end(), [&](const Route& x) { return x.source == si; });
        if (it == routes.end()) continue;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (!it->ended) { it->ended = true; ++ended; }
            continue;
        }
        if (!s) continue;
        if (first < 0) first = ts;
        s->SetSampleTime(ts - first);   // start at zero
        if (it->ac3) {
            ComPtr<IMFMediaBuffer> buf;
            BYTE* p = nullptr;
            DWORD len = 0;
            if (FAILED(s->ConvertToContiguousBuffer(&buf)) || FAILED(buf->Lock(&p, nullptr, &len)))
                return fail(trw(L"Error al leer el audio.", L"Error reading the audio."), 0);
            const auto* pcm = reinterpret_cast<const int16_t*>(p);
            const size_t frames = len / (2 * it->channels);
            Ac3Out& a = *it->ac3;
            bool ok;
            if (a.fold71) {
                Downmix71To51(pcm, frames, a.folded);
                ok = a.enc->Encode(a.folded.data(), frames, a.bytes);
            } else {
                ok = a.enc->Encode(pcm, frames, a.bytes);
            }
            buf->Unlock();
            if (!ok || !a.Flush()) return fail(trw(L"Error al codificar AC-3.", L"Error encoding AC-3."), 0);
        } else if (it->split) {
            for (UINT32 c = 0; c < it->channels; ++c)
                if (ComPtr<IMFSample> m = MonoSample(s.Get(), it->channels, c)) {
                    m->SetSampleTime(ts - first);
                    it->outs[c].writer->WriteSample(it->outs[c].stream, m.Get());
                }
        } else {
            hr = it->outs[0].writer->WriteSample(it->outs[0].stream, s.Get());
            if (FAILED(hr)) return fail(trw(L"Error al escribir.", L"Error writing."), hr);
        }
        if (progress && duration > 0) *progress = std::clamp(static_cast<float>(ts) / static_cast<float>(duration), 0.0f, 0.99f);
    }
    for (auto& rt : routes) {
        if (rt.ac3) {
            Ac3Out& a = *rt.ac3;
            const bool own = a.file != nullptr;   // a raw .ac3 (else a track of the video file)
            if (!a.enc->Finish(a.bytes) || !a.Flush() || (own && fclose(a.file) != 0)) {
                a.file = nullptr;
                return fail(std::wstring(trw(L"No se pudo cerrar ", L"Could not finish ")) + a.path, 0);
            }
            a.file = nullptr;
            if (own) r.files.push_back(a.path);
        }
    }
    for (auto& rt : routes)
        for (auto& o : rt.outs) {
            if (FAILED(hr = o.writer->Finalize())) return fail(std::wstring(trw(L"No se pudo cerrar ", L"Could not finish ")) + o.file, hr);
            r.files.push_back(o.file);
        }
    if (progress) *progress = 1;
    r.ok = true;
    return r;
}
