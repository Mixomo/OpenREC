#include "remux.h"

#include "i18n.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>

std::wstring FfmpegPath() { return ExeDir() + L"\\ffmpeg.exe"; }

bool FfmpegAvailable() { return GetFileAttributesW(FfmpegPath().c_str()) != INVALID_FILE_ATTRIBUTES; }

bool NeedsFfmpeg(const Settings& s) {
    return s.container == Container::MKV || s.container == Container::MOV || s.container == Container::AVI ||
           s.container == Container::WebM || s.audioCodec == AudioCodec::MP3;
}

std::wstring ConvertedName(const std::wstring& mp4Path, Container c) {
    std::wstring stem = mp4Path.size() >= 4 ? mp4Path.substr(0, mp4Path.size() - 4) : mp4Path;
    const size_t rec = stem.find(L"-rec");   // the recording's own marker (Recorder::Start)
    if (rec != std::wstring::npos) stem.erase(rec, 4);
    return stem + ContainerExt(c);
}

bool RunFfmpeg(const std::wstring& args, std::wstring& err) {
    if (!FfmpegAvailable()) {
        err = trw(L"Falta ffmpeg.exe junto a OpenREC.exe", L"ffmpeg.exe is missing next to OpenREC.exe");
        return false;
    }
    std::wstring buf = L"\"" + FfmpegPath() + L"\" " + args;   // CreateProcessW may modify its command line
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        err = std::wstring(trw(L"No se pudo ejecutar ffmpeg.exe", L"Could not run ffmpeg.exe")) + L" (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (code != 0) {
        err = std::wstring(trw(L"ffmpeg falló (código ", L"ffmpeg failed (code ")) + std::to_wstring(code) + L")";
        return false;
    }
    return true;
}

std::string FfmpegStderr(const std::wstring& args) {
    if (!FfmpegAvailable()) return {};
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return {};
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    std::wstring buf = L"\"" + FfmpegPath() + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdError = wr;
    si.hStdOutput = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::string out;
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(wr);
        wr = nullptr;
        char chunk[4096];
        DWORD n = 0;
        while (ReadFile(rd, chunk, sizeof(chunk), &n, nullptr) && n) out.append(chunk, n);
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (wr) CloseHandle(wr);
    CloseHandle(rd);
    return out;
}

std::vector<float> AudioPeaks(const std::wstring& path, double duration, size_t bins) {
    std::vector<float> peaks;
    if (!FfmpegAvailable() || duration <= 0 || bins == 0) return peaks;
    constexpr int kRate = 4000;   // samples per second read back: plenty for a picture of the sound
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 16)) return peaks;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    const std::wstring args = L"-hide_banner -nostdin -loglevel error -i \"" + path + L"\" -vn -ac 1 -ar " +
                              std::to_wstring(kRate) + L" -f s16le pipe:1";
    std::wstring buf = L"\"" + FfmpegPath() + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = nul ? nul : wr;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(wr);
        wr = nullptr;
        peaks.assign(bins, 0.0f);
        const double total = duration * kRate;   // samples expected over the whole file
        double count = 0;                        // samples seen so far
        std::vector<char> chunk(1 << 16);
        std::vector<char> carry;                 // half a sample left at a chunk's end
        DWORD n = 0;
        while (ReadFile(rd, chunk.data(), static_cast<DWORD>(chunk.size()), &n, nullptr) && n) {
            carry.insert(carry.end(), chunk.begin(), chunk.begin() + n);
            size_t i = 0;
            for (; i + 1 < carry.size(); i += 2) {
                const int16_t v = static_cast<int16_t>(static_cast<uint8_t>(carry[i]) | (static_cast<uint8_t>(carry[i + 1]) << 8));
                const float a = std::fabs(static_cast<float>(v)) / 32768.0f;
                const size_t bin = std::min(bins - 1, static_cast<size_t>(count * bins / total));
                peaks[bin] = std::max(peaks[bin], a);
                count += 1;
            }
            carry.erase(carry.begin(), carry.begin() + static_cast<std::ptrdiff_t>(i));
        }
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (code != 0) peaks.clear();
    }
    if (wr) CloseHandle(wr);
    if (nul) CloseHandle(nul);
    CloseHandle(rd);
    return peaks;
}

MediaInfo ProbeMedia(const std::wstring& path) {
    MediaInfo m;
    const std::string text = FfmpegStderr(L"-hide_banner -nostdin -i \"" + path + L"\"");
    // "  Duration: 00:01:02.34, start: ..."
    const size_t d = text.find("Duration: ");
    if (d != std::string::npos) {
        int h = 0, mi = 0;
        double s = 0;
        if (sscanf_s(text.c_str() + d + 10, "%d:%d:%lf", &h, &mi, &s) == 3) m.duration = h * 3600.0 + mi * 60.0 + s;
    }
    // stream lines: "Stream #0:0...: Video: ..." (a line ending in "(attached pic)" is cover art)
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = text.substr(pos, eol - pos);
        if (line.find("Stream #") != std::string::npos) {
            if (line.find(": Audio:") != std::string::npos) m.hasAudio = true;
            const size_t v = line.find(": Video:");
            if (v != std::string::npos && line.find("attached pic") == std::string::npos && !m.hasVideo) {
                m.hasVideo = true;
                // comma-separated fields: codec, pixel format, "WxH [SAR ...]", "N fps", "N tbr", ...
                double tbr = 0;
                size_t a = v + 8;
                while (a < line.size()) {
                    size_t c = line.find(", ", a);
                    if (c == std::string::npos) c = line.size();
                    const std::string f = line.substr(a, c - a);
                    int w = 0, h = 0;
                    if (m.width == 0 && sscanf_s(f.c_str(), "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
                        m.width = w;
                        m.height = h;
                    }
                    if (f.size() > 4 && f.compare(f.size() - 4, 4, " fps") == 0) m.fps = atof(f.c_str());
                    if (tbr == 0 && f.size() > 4 && f.compare(f.size() - 4, 4, " tbr") == 0) tbr = atof(f.c_str());
                    a = c + 2;
                }
                if (m.fps == 0) m.fps = tbr;
            }
        }
        pos = eol + 1;
    }
    m.ok = m.duration > 0 && (m.hasVideo || m.hasAudio);
    return m;
}

bool ConvertWithFfmpeg(const std::wstring& in, const std::wstring& out, Container c, VideoCodec codec, AudioCodec a,
                       uint32_t kbps, bool faststart, std::wstring& err) {
    // Video: copied when the container takes the codec as it is. WebM takes only VP8/VP9/AV1, so it is
    // re-encoded (VP9, realtime); AVI takes H.264 only, so other codecs are re-encoded to H.264.
    std::wstring video = L"-c:v copy";
    if (c == Container::WebM) video = L"-c:v libvpx-vp9 -b:v 0 -crf 32 -deadline realtime -cpu-used 6 -row-mt 1";
    else if (c == Container::AVI && codec != VideoCodec::H264) video = L"-c:v libx264 -preset veryfast -crf 18 -pix_fmt yuv420p";

    // Audio: the MP4 holds the chosen codec (AAC only when the final one is MP3). It is copied whenever the
    // container takes it. A lossless codec that the container refuses is re-encoded to the other lossless
    // one (ALAC <-> FLAC: no loss). WebM takes only Opus / Vorbis: it gets Opus.
    const std::wstring k = std::to_wstring(kbps) + L"k";
    std::wstring audio;
    switch (a) {
        case AudioCodec::MP3:  audio = L"-c:a libmp3lame -b:a " + k + L" -ac 2"; break;   // MP3 is stereo only
        case AudioCodec::FLAC:
            if (c == Container::WebM) audio = L"-c:a libopus -b:a " + k;
            else if (c == Container::MOV) audio = L"-c:a alac";   // MOV takes ALAC, not FLAC
            else audio = L"-c:a copy";
            break;
        case AudioCodec::ALAC:
            if (c == Container::WebM) audio = L"-c:a libopus -b:a " + k;
            else if (c == Container::AVI) audio = L"-c:a flac";   // AVI takes FLAC, not ALAC
            else audio = L"-c:a copy";
            break;
        case AudioCodec::AC3:
            if (c == Container::WebM) audio = L"-c:a libopus -b:a " + k;
            else audio = L"-c:a copy";
            break;
        default:   // AAC
            if (c == Container::WebM) audio = L"-c:a libopus -b:a " + k;
            else audio = L"-c:a copy";
            break;
    }

    std::wstring flags = L"-movflags +faststart";
    if (!(c == Container::MOV || (c == Container::MP4 && faststart))) flags.clear();

    const std::wstring args = L"-hide_banner -nostdin -y -loglevel error -i \"" + in + L"\" -map 0:v:0 -map 0:a? " + video + L" " +
                              audio + L" " + flags + L" \"" + out + L"\"";
    return RunFfmpeg(args, err);
}
