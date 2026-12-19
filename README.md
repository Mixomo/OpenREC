<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.svg">
  <source media="(prefers-color-scheme: light)" srcset="docs/logo-light.svg">
  <img alt="OpenREC" src="docs/logo-light.svg" width="360">
</picture>

<p><b>A fast, native screen recorder for Windows — hardware encoding, multi-track audio and a built-in metrics overlay.</b></p>

<p>
  <img alt="Windows 10 | 11" src="https://img.shields.io/badge/Windows-10%20%7C%2011-2C2D31?style=flat-square&logo=windows&logoColor=white">
  <img alt="x64 | x86" src="https://img.shields.io/badge/arch-x64%20%7C%20x86-2C2D31?style=flat-square">
  <img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-E5484D?style=flat-square&logo=cplusplus&logoColor=white">
  <img alt="Records DirectX 9-12 | Vulkan | OpenGL" src="https://img.shields.io/badge/records-DirectX%209%E2%80%9312%20%7C%20Vulkan%20%7C%20OpenGL-2C2D31?style=flat-square">
  <img alt="Media Foundation" src="https://img.shields.io/badge/Media%20Foundation-MFT-2C2D31?style=flat-square">
  <img alt="English | Español" src="https://img.shields.io/badge/UI-English%20%7C%20Espa%C3%B1ol-E5484D?style=flat-square">
</p>

<p><b>English</b> &nbsp;·&nbsp; <a href="README.es.md">Español</a></p>

<br>

<img src="docs/screenshots/record.png" alt="OpenREC Record page: what to record, frame rate and aspect ratio" width="860">

</div>

<br>

## Overview

OpenREC is a screen recorder for Windows 10 and 11 built directly on the platform: DXGI Desktop
Duplication and Windows.Graphics.Capture for capture, a zero-copy GPU pipeline for colour conversion and
overlays, Media Foundation encoder MFTs driven by hand, WASAPI for audio and ETW for frame timing.
Games and apps on any graphics API — Direct3D 9 to 12, Vulkan, OpenGL — are captured the same way, and the
metrics overlay names the API each one uses. It ships as a
**single self-contained `.exe`** — no runtime, no redistributable, no background service.

## Highlights

| | |
|---|---|
| **Hardware encoding** | NVIDIA NVENC, AMD AMF and Intel Quick Sync on every GPU, with zero-copy when the encoder sits on the capturing GPU. H.264, HEVC (8/10-bit) and AV1. |
| **HDR** | FP16 capture of an HDR desktop, recorded as HDR10 (BT.2020 + PQ) or tone-mapped to SDR. |
| **Multi-track audio** | Any number of outputs, microphones and individual applications, mixed in stereo, 5.1 or 7.1, with an optional separate track per source. |
| **Metrics overlay** | Application FPS, 1 % / 0.1 % lows, frame-time graph, CPU/GPU/RAM telemetry — on screen, in the video, or both. |
| **Keys & pointer** | Key presses, shortcuts and clicks overlay; pointer highlight and click effects (rings, Android-style touch, water drop). |
| **Benchmark** | Measures every encoder on your hardware and recommends codec, frame rate and bitrate. |
| **Tools** | Screenshots (PNG/JPEG), audio-only recording, export of tracks, channels or video without re-encoding, and animated GIFs. |
| **Trim** | Opens the last recording (or any audio or video file) and cuts both ends: waveform, playback with the space bar, zoom, and a saved cut next to the original. |
| **More formats** | MKV, MOV, AVI and WebM containers and MP3 audio for videos, converted by the bundled ffmpeg; MP4 *fast start* so the file plays while it downloads. |
| **Native & light** | Fluent design with Mica, per-monitor DPI, English and Spanish, x64 and 32-bit builds. |

## Screenshots

<table>
  <tr>
    <td width="50%" valign="top"><img src="docs/screenshots/video.png" alt="Video page"><br><sub><b>Video</b> — codec, encoder, rate control, frame rate and display sync</sub></td>
    <td width="50%" valign="top"><img src="docs/screenshots/audio.png" alt="Audio and mixer page"><br><sub><b>Audio &amp; mixer</b> — channel layout, tracks, codecs and the live mixer</sub></td>
  </tr>
  <tr>
    <td width="50%" valign="top"><img src="docs/screenshots/overlay.png" alt="Metrics overlay page"><br><sub><b>Metrics overlay</b> — on screen or in the video, layout and content</sub></td>
    <td width="50%" valign="top"><img src="docs/screenshots/keysmousepointer.png" alt="Keys, mouse and pointer page"><br><sub><b>Keys, mouse &amp; pointer</b> — key and click overlay, pointer modes and click effects</sub></td>
  </tr>
  <tr>
    <td colspan="2" align="center"><img src="docs/screenshots/tools.png" alt="Tools page" width="50%"><br><sub><b>Tools</b> — screenshots and export of tracks, channels, video, AC-3 and GIF</sub></td>
  </tr>
</table>

## Requirements

| | Minimum |
|---|---|
| **OS** | Windows 10 or 11, 64-bit or 32-bit |
| **GPU for recording** | Any DirectX 11-class GPU (feature level 11_0) — any Windows 10 driver from the last decade. This is the interface Windows' capture APIs and hardware encoders exchange frames through, not a limit on what you record |
| **GPU for the interface** | Direct3D 10.x, or the WARP software renderer |
| **CPU** | SSE2 (no AVX required) |
| **Hardware encoding** | Any GPU whose driver exposes an encoder MFT — NVENC, AMF or Quick Sync (AV1: RTX 40, RX 7000, Arc / Core Ultra); otherwise Windows' software encoders |

## Getting started

1. Download the latest release from the [**Releases**](https://github.com/Mixomo/OpenREC/releases) page:
   - `OpenREC-<version>-win-x64.zip` — 64-bit Windows 10/11 (recommended)
   - `OpenREC-<version>-win-x86.zip` — 32-bit Windows 10

   Or get the same files from the [SourceForge mirror](https://sourceforge.net/projects/openrec/files/):

   [![Download OpenREC](https://a.fsdn.com/con/app/sf-download-button)](https://sourceforge.net/projects/openrec/files/latest/download)

2. Extract the whole folder anywhere you can write to — Desktop, Documents, a USB drive.
3. Run **`OpenREC.exe`**. No installer, no administrator rights, no runtime to install.

On first launch OpenREC lists the hardware it found and offers a short benchmark that picks the best
encoder and settings for your PC — nothing runs until you choose **Start benchmark** or **Skip**.

| | |
|---|---|
| **Recordings** | `Videos\OpenREC` by default — change it on the *Record* page (*Save → Output folder*) or in *Settings* |
| **Settings** | `settings.ini` next to `OpenREC.exe` — the release is portable. Delete `OpenREC.portable` to keep them in `%APPDATA%\OpenREC` instead. *Import* / *Export* at the bottom of the navigation save a copy to any file or load one (e.g. to move them to another PC) |
| **Update** | Replace the files of the folder; `settings.ini` is kept |
| **Uninstall** | Delete the folder |
| **Optional** | CPU temperature and power need the free [PawnIO](https://pawnio.eu) driver, offered under *Hardware → CPU sensors* |

The release folder contains `OpenREC.exe`, `aften.dll` (the AC-3 encoder), the `OpenREC.portable`
marker, a short `README.txt` and the third-party licences.

## Features

### Capture

- **Full display** through Windows.Graphics.Capture on Windows 11 24H2 and later (borderless, every refresh,
  in step with the display, and PresentMon keeps working), or DXGI Desktop Duplication on older systems or
  when chosen in *Video*; both include on-screen overlays (RTSS, FrameView, Steam). While a full display is
  recorded through Windows.Graphics.Capture, Windows composes the screen, so a full-screen game loses
  *Independent Flip* and G-Sync / FreeSync (measured with PresentMon: *Composed: Flip* from start to stop);
  Desktop Duplication keeps *Hardware: Independent Flip*.
  For one game, window mode with game capture is the better choice.

- **Single window** through Windows.Graphics.Capture — even when covered, without the yellow border.

- **Game capture** (window mode, opt-in): OpenREC loads a small hook (`openrec-hook64.dll` /
  `openrec-hook32.dll`) into a Direct3D 9, 9Ex, 10, 11 or 12, Vulkan or OpenGL game and copies each frame
  there, before it is shown. Vulkan games load it as a Vulkan layer, which OpenREC registers for the current
  user only while it is open with the option on (and removes when it closes): Vulkan programs started with
  OpenREC closed never load it, and a Vulkan game started before OpenREC is recorded as a window until it is
  restarted. OpenGL games go through
  `WGL_NV_DX_interop2`; Direct3D 9's Present is detoured with Microsoft Detours. A game running as
  administrator is handled too: Windows asks for permission (UAC) to load the hook when recording starts,
  or none at all after **Restart as administrator** (next to the option).

  Windows.Graphics.Capture makes the desktop compositor take over the game (*Composed: Flip*), which turns off G-Sync / FreeSync and makes motion stutter on screen while recording.
  With game capture the game stays in *Hardware: Independent Flip* with VRR, and the video gets exactly one
  frame per game frame: the game keeps its own frame pacing while recording, where window capture makes it
  follow the compositor's refresh steps.

  Works with 32-bit and 64-bit games
  with HDR10 and scRGB back buffers (OpenGL FP16 and Direct3D 9 FP16 too), 10-bit, and multisampled back
  buffers. When the hook cannot be used (a Vulkan game started before OpenREC, the UAC prompt declined,
  missing files, a detected anti-cheat, or frame generation with its own swap chain: XeSS-FG, DLSS-G, FSR
  frame generation, whose generated frames the hook cannot copy safely), the window is recorded through
  Windows.Graphics.Capture as usual (generated frames included; *Games with frame generation* turns game
  capture back on for them, with a warning: it can crash the GPU)
  and the app says why.

  OpenREC never waits on the game's GPU: if the game stops completing frames (a hang, a
  driver reset), recording stops after 3 s and the file is saved.

  **Do not use it in online games with anti-cheat**: an injected DLL can get the
  account banned.

- **Resolution**: native, lower or higher than the display (GPU-scaled: 4K or 8K from a 1440p screen), from
  a preset list that shows the real width × height for the chosen aspect, or any custom height. H.264 goes up
  to 4096 per side, HEVC and AV1 to 8192.

- **Aspect ratios**: native, 16:9, 16:10, 21:9, 32:9, 4:3, 3:2, 1:1, 4:5, 9:16 — letterboxed, never stretched.

- **Frame rate**: 1–500 fps, paced by a wall clock that drops (and counts) late frames so audio and video never drift.
  Chips offer the rates that divide the display's refresh rate and the
  common gaming / competitive rates (30, 60, 120, 144, 165, 180, 240, 360, 480; those above the display's refresh
  rate shown faint), with a warning when the chosen rate does not divide the refresh rate. Above about 240 fps
  the encoder has little headroom; 540–1000 Hz monitors exist, but recording that many frames is not practical.

- **Frame rate comparison** (*Video → Compare frame rates*): the same capture recorded as several outputs,
  each taking a new image at its own rate. **Grid**: 2 to 4 outputs at full size in one bigger video that runs
  at the highest rate (2 side by side, 3 or 4 in two rows: twice the capture's width, and twice its height
  with 3 or 4, so HEVC or AV1; an output at a lower rate keeps its image until its next turn). **Split**: A / B
  in a single output, the left half at one rate and the right half at another, with a thin line between them.
  **Files**: 2 to 4 full videos recorded at once, each at its own rate and with the audio, named after the
  output and its rate (`…_1-120fps.mp4`); each file has its own encoder (NVENC allows 8 at once). With
  *Metrics in the video* on, each output gets its own panel with its own FPS, frame time, graph and lows (the
  sensors are shared). The pointer is drawn in every output.

- **Sync with the display** (on by default; window capture and full display through Windows.Graphics.Capture): frames are taken in the middle of a refresh
  interval, locked to the monitor's vblank, so a rate that divides the refresh rate takes evenly spaced frames
  of those shown — no judder from frames taken right at a flip.
  Windows.Graphics.Capture is no longer capped at 60 fps by Windows.

- **Variable frame rate (VRR)** (*Record* and *Video* pages, off by default): each new image is saved once, stamped
  with the moment it was presented, instead of being repeated or skipped to fit a fixed rate, so the file keeps
  the game's real pace (no judder when its fps vary); the chosen fps become the maximum. Exact with
  *Game capture* (the hook's Present time); window and display capture get the times Windows composes the
  frames at. MP4, fragmented MP4 and MPEG-PS. Plays smoothly on a VRR display in a player that honours the
  timing (mpv); browsers and sites such as YouTube turn it into a fixed rate. In a frame-rate comparison every
  output still takes images at its own rate, and the video (grid, split) or each file keeps them at the moment
  the game showed them: the fastest output shows the game's real pace next to the fixed rates.

- **Countdown** of 3, 5 or 10 s before recording starts, shown on the *Record* page and over the area to be
  recorded (never in the recording itself); press start again to cancel.

- **Hide OpenREC from captures**: the main window is left out of every capture (OpenREC's own, screenshots
  and other recorders) while staying visible to you.

- **Pointer**: shown, hidden, highlighted (soft halo) or clicks only. Clicks are drawn as coloured rings, as an
  Android-style touch disc that follows the pointer while a button is held, or as a water-drop ripple; the
  *Keys, mouse and pointer* page has an area to try each one.

### Video

- **Codecs**: H.264, HEVC Main/Main10 and AV1.

- **Containers**: MP4, fragmented MP4 (stays playable after a crash; H.264 only, so HEVC falls back to
  MPEG-PS and AV1 to MP4) and MPEG-PS `.mpg` (Windows' MPEG-2 writer; single audio track — per-source
  tracks fall back to the mix). Older versions saved these files as `.ts`, but they are MPEG-PS too.

- **More containers** (converted by the bundled ffmpeg when the recording stops): **MKV**, **MOV**, **AVI**
  and **WebM**. The recording is first written as an MP4 and then converted: MKV and MOV copy the video
  as is (fast); AVI takes only H.264, so other codecs are re-encoded to it; WebM takes VP9/AV1 and Opus, so
  its video is re-encoded (slow for long recordings).

- **MP4 fast start** (on by default): the MP4 index is written at the start of the file, so the video plays
  while it downloads or uploads (web, messaging). No effect on fragmented MP4.

- **Encoders**: every encoder each GPU's driver exposes plus Windows' software encoders. Each one is
  test-opened in 8 and 10 bit at start-up; those the chip cannot run are marked and skipped.

- **Data paths**: zero copy, cross-GPU copy or system memory (software encoders).

- **Rate control**: CBR, VBR with a capped peak, or constant quality; 2 s GOP, no B-frames.

- **HDR**: FP16 (scRGB) capture with Windows HDR on; HDR10 output or SDR tone-mapped to Windows' SDR
  white level. Missing HEVC colour metadata (Intel QSV, software HEVC) is patched into the VUI.

### Audio

- Sources: **output** (device loopback), **input** (microphone, line-in) and **application** (one process
  tree; defaults to the captured window's app), mixed at 48 kHz in stereo, 5.1 or 7.1.

- Each source runs through a 40 ms jitter buffer with gentle drift-compensating resampling, so device clocks
  that differ slightly from each other never cause clicks or pops.

- Visual mixer with per-channel meters (live even while idle), −60 to +12 dB gain and mute — both
  adjustable during recording.

- Every slider in the app has a box on its right to type the exact value (applied with Enter, Esc cancels) and goes back
  to its default value with a double click.

- **MP3 for videos**: the audio of a video file can be MP3 (stereo, encoded by ffmpeg when the recording
  stops). Its source is the AAC of the recording, so it is encoded twice; lossless and AC-3 audio keep
  their own codec, converted only when the container asks for it.

- **Tracks**: the mix only, the mix plus one track per source, or one track per source.

- **Codecs**: AAC 96–320 kbit/s (up to 5.1), FLAC or ALAC (lossless; use FLAC for 7.1), or **AC-3 (Dolby
  Digital)** 192–640 kbit/s up to 5.1 — in MP4 and MPEG-PS, one AC-3 track per source when tracks are split.

- **Audio-only recording** to M4A (AAC/ALAC), FLAC, WAV, MP3 or AC-3 (`.ac3`); single-track formats get one
  file per track.

- **Video only**: the third recording type on the *Record* page — a video file with no audio track at all
  (the mixer is not even opened).

- **AC-3** is encoded by Windows' own Dolby Digital encoder for mono and stereo and by the bundled free
  encoder [Aften](https://aften.sourceforge.net) for multichannel. AC-3 has no 7.1 mode: a 7.1 mix is recorded
  as 5.1 — WAV, FLAC and ALAC keep the full 7.1.

### Metrics overlay

- **Application FPS** — current, average, min/max, 1 % and 0.1 % lows — plus frame time and a frame-time
  graph that marks stutters in red. Read from DXGI, Direct3D 9 and kernel graphics (DxgKrnl) *Present*
  events over ETW — the kernel events also count Vulkan, OpenGL and driver frame generation — falling back
  to changes in the captured content. ETW needs administrator rights or membership of the *Performance Log
  Users* group; without either, the Data sources card offers **Restart as administrator**.

- Live without recording: the overlay follows the chosen window or display as soon as you change it, and
  redraws at the monitor's refresh rate.

- **CPU** usage, effective clock, power, temperature, per-core load and temperature, P/E cores;
  **GPU** usage, clock, power, temperature, hotspot, memory temperature, fan, VRAM; **RAM**.

- **Customisable**: full, compact or minimal layout; scale, width, font, background, opacity, blur, corner
  radius, every colour and every warning threshold.

- **On screen** (click-through and excluded from all captures) and/or **burned into the video**;
  drag and resize panels in edit mode.

### Keys and mouse overlay

Key presses, shortcuts, mouse buttons and the scroll wheel, on screen and/or in the video, movable and
resizable. A *shortcuts only* mode never shows what you type.

### Tools

- **Trim**: opens the last recording automatically (or any audio or video file you import) and lets you
  cut both ends freely on a bar with the file's waveform. The monitor shows the video at its own size,
  aspect ratio and frame rate; the space bar plays the cut from the playhead (sound through ffplay, the
  picture of a video from an ffmpeg pipe). The bar zooms with the buttons, the slider or the mouse wheel
  (around the pointer), and right-drag pans. *Save cut* writes `name-trim.mp4` (video, H.264 + AAC) or
  `name-trim.m4a` (audio) next to the original.

- **Screenshots** in PNG or JPEG from the button, tray, recording bar or hotkey; while recording they are
  taken from the recorded frame itself.

- **Export** any recording without re-encoding the video: audio tracks to WAV, FLAC, MP3, M4A or
  **AC-3 (Dolby Digital)**; split channels to mono WAV (`_L`, `_R`, `_C`, `_LFE`…); the video stream alone; or
  **video + AC-3**: the video copied as is with every audio track converted to AC-3, in a new MP4.

- **AC-3** export writes one `.ac3` per track (the mix or each stem), or AC-3 tracks next to the copied
  video, up to 5.1 at 192–640 kbit/s. 7.1 tracks are folded to 5.1 (side and back channels summed at −3 dB).

- **Animated GIF** of a recording or part of it (start and length), encoded by OpenREC itself:

  - height (original, 720p down to 160p, or any value) and 1–100 fps (the recording's presets that fit:
    the display's divisors and common rates; GIF frame times are in 1/100 s, so 100 is the format's limit,
    and above 50 most decoders — browsers, Discord — slow the GIF down: the app warns), playback speed 25–400 %, frame limit;

  - 2–256 colours, one palette for the whole GIF or one per frame, and dithering (none, Floyd–Steinberg or ordered);

  - quality presets from *Best* to *Smallest*, plus a frame-to-frame tolerance (lossy compression):
    only the changed area of each frame is stored, and identical frames are merged;

  - loops forever, once or N times. HDR10 recordings are tone-mapped to SDR.

### Benchmark and CPU optimisation

- Measures the frame rate each working encoder sustains at the recorded display's resolution, and the
  audio-mixing throughput of one CPU thread. It runs in a child process, so a driver fault cannot take
  the application down.

- Recommends encoder, codec, resolution, frame rate and bitrate with 1.5× headroom (a game shares the
  GPU), HDR10 when the display is in HDR, and an audio layout matching the default output device.

- **CPU optimisation** (on by default) opts OpenREC out of EcoQoS background throttling and, on Ryzen
  parts with several CCDs, keeps its threads on the CCD a game uses least (the one without 3D V-Cache on
  X3D models).

### Interface

- Fluent design with Mica, cards and side navigation; **OpenREC** (graphite and red) or **Windows**
  (system theme and accent) skin.

- English and Spanish, following Windows by default; the overlays follow the same language.

- Per-monitor DPI awareness with independent interface scale (75–200 %) and text size (80–150 %). Nothing is cut off at
  any combination: rows whose control does not fit beside the text put it underneath, text wraps inside its card and
  button groups move to more lines.

- **Recording bar**: a floating bar (never recorded) with the time, pause and stop, plus up to 8 quick
  actions chosen and ordered in *Settings → Recording bar*: microphones, computer sound, the captured app's sound (keep only the
  microphone), screenshot,
  show / hide the pointer, pointer look (normal, highlighted, clicks only, hidden), keys and mouse in the
  video / on screen, metrics in the video / on screen, move panels and open OpenREC. Every one works in
  the middle of a recording; hover a button for its name and state. Pause, change what you need, resume.

  By default it stays in sight over full-screen apps and games too (never in the recording). Any window drawn
  over a game makes Windows compose it, which turns VRR off while it shows, and some drivers do not turn it
  back on until the game recreates its swap chain: for gaming, turn *Over full-screen games* off and the bar
  (and the recording-saved notice) steps aside while a full-screen game is in front (back on Alt+Tab).

  The *Show / hide recording bar* shortcut (Ctrl+Shift+F5, configurable) shows or
  hides it at any time, also over a full-screen game.

- **Tray**: closing the window sends OpenREC to the tray or exits it, and minimising goes to the taskbar or
  the tray — both chosen in *Settings*, along with *Start with Windows* (hidden in the tray). Right-click the
  tray icon for the status and time, start / stop / pause, screenshot, what to record (type, display or
  window), microphone, computer-sound and captured-app mute, pointer mode and click effect, the overlays, the recordings
  folder and the last recording, and those same options.

- **Presets**: save the whole configuration under a name and switch from the drop-down at the bottom of the
  navigation, next to *Import* / *Export* settings; rename or delete them there too. The built-in *Default*
  preset (first in the list, the one a new install starts on) brings back the neutral setup for recording
  apps and the screen: full display, H.264 at 60 fps, no game capture, variable frame rate, metrics or
  overlays, and the recording bar always in sight. It keeps the language, look, output folder, tray and
  hotkeys, and cannot be overwritten, renamed or deleted.

- **Saved notice**: stopping from the recording bar or a hotkey shows a green ✓ with the file name (red if
  saving failed); over a full-screen game only when the bar is, for the same reason.

- A dedicated **Hotkeys** page with fully re-assignable global hotkeys; each one shows whether it is active,
  unassigned, duplicated or taken by another app:

  | Action | Default |
  |---|---|
  | Start / stop | `Ctrl` `Shift` `F6` |
  | Pause / resume | `Ctrl` `Shift` `F7` |
  | Screenshot | `Ctrl` `Shift` `F8` |
  | Mute microphones | `Ctrl` `Shift` `F9` |
  | Metrics overlay | `Ctrl` `Shift` `F10` |
  | Keys overlay | `Ctrl` `Shift` `F11` |
  | Mute computer sound | — |
  | Show OpenREC | — |
  | Mute the captured app | — |

## CPU sensors

Usage and clocks come from Windows performance counters and NVIDIA GPUs are read through NVML. CPU
temperature and power require a kernel driver:

- **PawnIO** (built in, 64-bit) — *Hardware → CPU sensors → Enable*. PawnIO is a signed, open-source
  driver ([pawnio.eu](https://pawnio.eu)); OpenREC links to its official installer when it is missing.
  Because PawnIO only accepts elevated callers, OpenREC starts a small elevated copy of itself (one UAC
  prompt) that only *reads* temperature and energy registers through the read-only functions of the
  embedded `IntelMSR` and `AMDFamily17` modules, and shares the values through memory only your user
  account can open. It exits together with OpenREC. After **Restart as administrator** (same card) the
  helper starts without a prompt.

  - **Intel**: per-core and package temperature (relative to TjMax), package and core power (RAPL).

  - **AMD Ryzen** (Zen 1–5): Tctl/Tdie, per-CCD temperature, package and core power.

- Alternatively **HWiNFO64** (with *Shared Memory Support*) or **LibreHardwareMonitor**, when running.

<details>
<summary><b>Command line</b></summary>

<br>

| Argument | Purpose |
|---|---|
| `--tray` | Start minimised to the tray |
| `--page=record\|video\|audio\|overlay\|input\|tools\|settings\|hardware` | Open on a given page |
| `--benchmark` | Run the benchmark as soon as the encoders are probed |
| `--no-welcome` | Do not show the first-start dialog |
| `--bench-worker <result> <progress> <display> [es\|en]` | Benchmark child process (started by the GUI) |
| `--selftest <log> key=value…` | Headless test run |

Self-test keys: `codec=`, `encoder=`, `seconds=`, `fps=`, `bits=10`, `channels=`, `acodec=`,
`container=mp4|fmp4|ps`, `tracks=mix|both|sources`, `kind=videoonly`, `kind=audio afile=m4a|alac|flac|wav|mp3|ac3`, `acodec=aac|flac|alac|ac3`, `ac3kbps=`,
`mode=window target=`, `game=1` (game capture), `gamefg=1` (also with frame generation), `vfr=1` (variable frame rate), `vklayer=1|0` (register / remove the Vulkan layer and exit), `gcpush=1` (game capture takes its handles the way games running as administrator hand them over), `display=`, `src=out[:device],in[:device],app[:exe]` (`_` stands for a space),
`tone=<device>`, `cursor=show|hide|highlight|clicks`, `clickfx=rings|touch|ripple`, `overlay=1`, `onscreen=1`, `keys=1`, `inputdemo=1`, `sensors=1`,
`lang=en|es`, `layout=full|compact|minimal`, `shot=1`, `screenshot=1 shotfmt=png|jpg`,
`export=<file> what=tracks|channels|video|videoac3|gif` (AC-3: `ac3kbps=`, `ac3backend=windows|aften`; GIF: `gifh=`, `giffps=`, `gifspeed=`, `gifcolors=`, `gifdither=none|fs|ordered`, `gifpal=global|frame`, `giftol=`, `gifloops=`, `gifmax=`, `gifstart=` / `giflen=` in tenths of a second), `bench=1`, `benchiso=1`, `pawnio=1` (run elevated),
`pawnhelper=1` (full PawnIO path including the UAC prompt), `listaudio=1`.

</details>

<details>
<summary><b>Verification</b></summary>

<br>

Tested on an i7-12700K with an RTX 3090 and Intel UHD 770, recording a 2560×1440 display at 180 Hz.
Every output file was inspected with `ffprobe` and fully decoded with `ffmpeg` without errors.

| Test | Result |
|---|---|
| NVENC H.264 / HEVC, zero copy, 1440p60 | ~0.3–1 ms per frame, no dropped frames |
| NVENC HEVC 1440p at 120 / 144 / 240 fps | 0 / 0 / 1 dropped |
| Quick Sync H.264 / HEVC, cross-GPU copy | ~2.5–3.5 ms per frame |
| HEVC 10-bit SDR and HDR10 (NVENC and Quick Sync) | Main10, `smpte2084` / `bt2020` |
| MP4, fragmented MP4, MPEG-PS (`.mpg`) | correct; MPEG-PS falls back to a single mixed track |
| Mix + one track per source / sources only | 3 / 2 audio tracks |
| Audio only: M4A AAC, M4A ALAC, FLAC, WAV, MP3 | correct |
| Export: tracks, split channels, video only | correct, track order preserved |
| AC-3 export: stereo stems (Windows), 5.1 and 7.1→5.1 (Aften), x64 and x86 | `ac3`, expected layout and bitrate, every channel at its level |
| AC-3 recording: MP4 stereo / 5.1 / 7.1→5.1, MPEG-PS 5.1, mix + 2 sources, audio-only `.ac3` | AC-3 tracks in sync with the video, every file decodes |
| Export video + AC-3 (MP4 with 3 AAC tracks) | video copied, 3 AC-3 tracks |
| GIF export: every palette / dithering / tolerance mode, 160p to 1440p, 40 / 50 / 60 / 100 fps (frame times 3+2 / 2 / 2+1 / 1 cs, exact total), range + speed, frame limit, loop count; from H.264 MP4, HEVC `.mpg` and HDR10 HEVC | valid GIF (FFmpeg decodes it without errors), exact frame count and duration, 35 dB PSNR against FFmpeg's scaled frame; HDR10 matches FFmpeg's own PQ→SDR conversion |
| Export video / video + AC-3 from `.mpg` / `.ts` (H.264 and HEVC, OpenREC's MPEG-PS and a real MPEG-TS) | every frame copied bit-exact (decoded MD5 identical) |
| AAC 96–320 kbit/s, stereo and 5.1 | requested bitrate in the file (5.1 at 160 is raised to 192: the encoder has no 160 there) |
| 5.1 / 7.1 channel mapping (per-channel test tone) | every channel at its exact level |
| Window capture, overlays, keys, pointer modes | correct |
| Interface layout (`OPENREC_LAYOUT_CHECK`): all 9 pages, scrolled top to bottom, at 8 combinations of interface scale (75–200 %), text size (80–150 %) and window size, in Spanish and English and with several settings states | 0 pieces of text cut off by a card, the scrollbar or a button edge (the check reads every glyph drawn and flags any that crosses its clipping edge); typing a value in a slider box and double-clicking a slider both apply and save it |
| Game capture: test game at 150 fps on a 180 Hz display (D3D11, D3D12, HDR10; 64-bit OpenREC with a 32-bit game and the reverse), PresentMon 2.6 | the game stays in *Hardware: Independent Flip* at 6.67 ms while recording; the video's frame counter steps by exactly 1 (3588 of 3589 steps in 24 s; WGC: 260 doubled + 260 dropped in 9 s); a second and third recording re-hook after the hook took itself out (all 7 APIs); falls back to WGC when the hook is missing |
| Game capture, Vulkan and OpenGL: the same test game (64-bit and 32-bit) and vkcube, PresentMon 2.6 | the game keeps its presentation mode (*Hardware: Legacy Flip* at 6.67 ms, as without recording); the frame counter steps by exactly 1 (Vulkan 1962 of 1963 steps, OpenGL 1962 of 1962); a second recording reuses the layer / hook; a Vulkan game started before the layer was registered falls back to WGC with a restart note; the layer is registered only while OpenREC is open (removed on exit); a Vulkan game started while OpenREC was open is still captured after OpenREC was closed and opened again (815 of 815 steps), one started with OpenREC closed does not load the layer |
| Game running as administrator, and **Restart as administrator** | test game started elevated (OpenREC cannot open it for handle duplication): injected through `runas`, the hook hands its handles over, 815 of 816 steps +1; the button opens an elevated OpenREC ("OpenREC (Administrator)") on the same page with the same settings once the old one has closed, and the row disappears there |
| Variable frame rate: test game at 97 fps, maximum 150, game capture (Direct3D 9, 9Ex, 10, 11, 12, Vulkan, OpenGL), window and display capture, MP4 / fragmented MP4 (H.264) / MPEG-PS, comparisons (files 150 / 60, grid 150 / 60, split 150 / 30); the same at a fixed rate | game capture, every API and container: one frame per Present, 10.3 ms apart (524–531 frames in 5.4 s, none repeated), audio as long as the video (fragmented MP4 gets each frame's real duration: its fragments are timed from them); window / display: the composition times (multiples of 6.7 ms); comparison: the 150 output every Present, the 60 output 326 frames (60 a second, 10.3 / 20.6 ms apart), the grid's 60 cell changing about 60 times a second; fixed rate unchanged |
| Game capture, a game whose fence never completes (test switch `OPENREC_GC_TEST_STUCK_FENCE` in the game's environment) | OpenREC does not hang: recording stops on its own after about 3 s with "the game stopped completing its frames on the GPU" and the file is saved; all APIs re-checked afterwards (steps of 1 as before) |
| Game capture, Direct3D 9 / 9Ex / 10, MSAA, FP16 and handle push: the test game (64-bit and 32-bit), PresentMon 2.6 | presentation mode unchanged (9Ex keeps *Hardware: Independent Flip*); frame counter steps by 1 in 1302–1306 of 1307 steps (D3D9, 9Ex, D3D10, each also with 4× MSAA; OpenGL 4× MSAA 1306 of 1306); OpenGL FP16 recorded as HDR; the handle push used for games running as administrator (forced with `gcpush=1`) on D3D12 and D3D9 |
| Frame rate comparison, 240 fps test game with game capture: files 120 / 60 / 30 / 24, grid 60 / 30 / 20 and 120 / 60 / 30 / 24, split 60 / 30 | files: four 2560×1440 HEVC files at 120 / 60 / 30 / 24 fps, same length (5.47 s), each with its AAC track and its own panel (41.7 ms on the 24 fps one), no frame dropped; grid of 3: 5120×2880, cells changing every 1 / 2 / 3 video frames exactly; grid of 4 at 120 fps: 5120×2880 is more than NVENC keeps up with (58 of 654 frames dropped); split: halves every 1 / 2 frames |
| Full-screen D3D12 test game while recording, PresentMon 2.6 | full display with Windows.Graphics.Capture: *Composed: Flip* from start to stop; with Desktop Duplication: *Hardware: Independent Flip* throughout, now also when starting and stopping (the saved notice no longer appears over the game, where it made it *Composed: Flip* for about 3 s; the recording bar steps aside the same way) |
| Upscaling from 1440p: 3840×2160 and 7680×4320 (HEVC), 3840×2160 (H.264); 32:9 and 4:5 | correct size, decodes; H.264 above 4096 refused with a message |
| Click effects: rings, touch, water drop (scripted clicks) | drawn at the click point, fade out in time |
| Screenshots while recording and standalone | PNG / JPEG, full resolution |
| Benchmark at 2560×1440 | NVENC HEVC ~430 fps, H.264 ~330; QSV HEVC ~280, H.264 ~290 → HEVC NVENC, 60 fps, 22 Mbps |
| PawnIO (Intel) | package and 12 per-core temperatures, package and core power |
| 32-bit build | recording, MPEG-PS, 5.1 tracks, audio only, export and benchmark correct |

</details>

## Known limitations

- **ffmpeg formats**: MKV, MOV, AVI and WebM depend on the bundled ffmpeg (`ffmpeg.exe`, GPL build); WebM
  re-encodes the video, and FLAC or ALAC inside MOV or AVI become ALAC or FLAC (lossless to lossless).
  Trim's playback uses `ffplay.exe`, bundled next to OpenREC.exe; without it, playback is disabled.

- **AV1** requires RTX 40, Radeon RX 7000 or Intel Arc / Core Ultra; **AMD AMF** and the AMD PawnIO path
  share the tested code paths but have not been verified on AMD hardware.

- Opening every encoder in quick succession occasionally faults inside a video driver (about 1 run in 8,
  x64 and x86). The benchmark therefore runs in a child process and retries — 0 failures in 10 runs.

- **32-bit build**: NVIDIA clock, power and temperature are unavailable (the driver ships `nvml.dll` for
  64-bit only), and PawnIO sensors are 64-bit only.

- Electron apps present from a separate GPU process, so their FPS falls back to capture changes.

- The on-screen overlay window is not visible over exclusive full-screen games (borderless windows work);
  it shows there after Alt+Tab.

- **PresentMon** (2.x) reports 0 FPS while a full display is recorded with Desktop Duplication (older Windows,
  or the option turned on): Desktop Duplication hides the presents from it. The default Windows.Graphics.Capture
  path does not affect it.

- **Game capture**: a Vulkan game has to be started with OpenREC already open (a Vulkan layer is chosen when
  the program starts; one started before is recorded as a window until it is restarted); while OpenREC is
  open with the option on, the layer is loaded (idle) into every Vulkan program started meanwhile, and
  refuses to load next to EasyAntiCheat or BattlEye. OpenGL
  needs `WGL_NV_DX_interop2` (NVIDIA, AMD and Intel drivers have it). Direct3D 9 (not 9Ex) has no way to share
  GPU memory, so its frames go through system memory: more CPU and bus load than the other APIs. Direct3D 9
  and 10 frames reach the recording one game frame later (no effect on smoothness). Frames the driver
  generates after the game presents (AMD Fluid Motion Frames, NVIDIA Smooth Motion) never exist inside the
  game, so no capture method that hooks the game can record them; frame generation inside the game (DLSS /
  FSR frame generation) is recorded. When a recording ends the hook frees its capture resources without
  making the game wait for the GPU, and takes its patches out of Direct3D 10/11/12 and OpenGL, so the game
  runs untouched until the next recording puts them back. The DLL itself stays loaded until the game exits
  (unloading code a game thread may be running could crash it); in Direct3D 9 and Vulkan it stays in the
  path but does nothing. Games with anti-cheat are refused on purpose.

- **G-Sync / FreeSync / VRR**: at a fixed frame rate (the default) the video plays at a constant rate, so
  for the smoothest result pick a frame rate that divides the refresh rate; while VRR varies the refresh,
  the display lock falls back to the normal clock. *Variable frame rate (VRR)* keeps each frame's real
  timing in the file instead, but the player still shows it on its own display clock, so only a player on a
  VRR display can reproduce it exactly, and some editors and web players handle such files poorly.

## Building from source

For developers. Requires Visual Studio 2022 (or its Build Tools) with the *Desktop development with C++*
workload.

```bat
build.bat              :: compile 64-bit → build\OpenREC.exe (to run and test)
build.bat x86          :: compile 32-bit → build-x86\OpenREC.exe
build.bat clean debug  :: options can be combined (clean = from scratch)
build.bat release      :: clean x64 + x86 builds + zips to share → dist\OpenREC-<version>-win-x64.zip / -win-x86.zip
build.bat release x64  :: only one architecture
```

`build.bat` locates Visual Studio 2022 with `vswhere` (and names any missing workload), uses its CMake or
installs one with `winget`, fetches the pinned Dear ImGui, Vulkan-Headers, Detours and Aften releases into `third_party\` (Aften's
archive is checked against its SHA-256), then builds
with CMake + Ninja (falling back to the *Visual Studio 17 2022* generator). The CRT is linked statically.
`build.bat release` stages each architecture in `dist\` with the files from `packaging\` and the licences, and
zips it. The version lives in `src\version.h`.

## Third-party software

- [Dear ImGui](https://github.com/ocornut/imgui) — MIT.

- PawnIO modules `IntelMSR` and `AMDFamily17` © namazso — LGPL-2.1 or later, unmodified; sources in
  [`third_party/pawnio`](third_party/pawnio).

- [Aften](https://aften.sourceforge.net) 0.0.8 (A/52 encoder) — LGPL-2.1, unmodified, built as the
  separate, replaceable `aften.dll`; OpenREC adds only a build config and an empty SIMD stub in
  [`third_party/aften-config`](third_party/aften-config).

- [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) 1.4.304 (headers used by the game
  capture layer) — Apache-2.0 or MIT; used under MIT.

- [Microsoft Detours](https://github.com/microsoft/Detours) 4.0.1 (detours Direct3D 9's Present in the game
  capture hook) — MIT, unmodified, linked statically into the hook.

<div align="right"><a href="#overview">Back to top ↑</a></div>

## Changelog

### 1.0.1 — 2026-12-19

- **Trim** page: opens the last recording (or an imported audio or video file) and cuts both ends freely,
  with the waveform, zoom (buttons, slider, mouse wheel), right-drag pan, playback with the space bar, the
  video at its native size and frame rate, and *Save cut*.
- **Formats**: MKV, MOV, AVI and WebM containers and MP3 audio for videos, converted by the bundled ffmpeg.
  Lossless and AC-3 audio keep their codec where the container allows it.
- **MP4 fast start** option, on by default.
- **Frame rates**: decimal rates (29.97, 59.94, 143.91…) in the typed field and in the presets; the sliders
  move in whole numbers.
- **Numeric fields**: whole-number settings accept only integers again, with their − and + buttons; real
  values (frame rate, dB) keep decimals.
- **Defaults**: 1080p output, 60 fps, AAC stereo at 192 kbit/s, video bitrate 16 Mbit/s (was 40).
- **Benchmark**: recommends H.264 (8-bit) and AAC only; a 7.1 device records 5.1.
- **Fixes**: a double click resets a slider again; codec names in the encoder list read on one line; several
  text cuts at high UI scales.
- **Languages**: recording status messages, capture / encoder / decoder errors and the key and metric overlay
  labels now appear in Spanish when the UI is in Spanish (they were English only). Technical names stay as they are.
