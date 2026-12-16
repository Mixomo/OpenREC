// Game capture: OpenREC's hook (openrec-hook64.dll / openrec-hook32.dll) is loaded into the game and
// copies every Present's back buffer into textures shared with OpenREC (D3D11 and D3D12 games).
// Unlike Windows.Graphics.Capture or Desktop Duplication, the game's swap chain keeps its
// presentation mode (Hardware: Independent Flip), so G-Sync / FreeSync stay active while recording,
// and the recording gets exactly one image per Present.
//
// Risky with anti-cheat (the hook is an unsigned DLL inside the game): GameCaptureBlocker refuses
// games where a known anti-cheat is present, and the recorder falls back to window capture (WGC). The
// same goes for games running frame generation with its own swap chain (XeSS-FG, DLSS-G, FSR FG).
#pragma once

#include "capture.h"

#include <memory>
#include <string>

// Non-empty: why the hook will not be loaded into this process (anti-cheat, frame generation unless
// `allowFrameGen`, missing files ...).
std::wstring GameCaptureBlocker(DWORD pid, bool allowFrameGen = false);

// Loads the hook (or reuses one loaded by an earlier recording) and waits for the first frame.
// `gameLuid` receives the adapter the game renders on when it differs from `dev`'s: open a device
// there and call again.
std::unique_ptr<CaptureSource> CreateGameCapture(ID3D11Device* dev, HWND hwnd, bool displayHdr, bool allowFrameGen, std::wstring& error,
                                                 LUID* gameLuid);

// Registers OpenREC's Vulkan layer for the current user (HKCU\SOFTWARE\Khronos\Vulkan\ImplicitLayers,
// manifests written next to the hook DLLs), or removes it. While registered, the layer is loaded into
// every Vulkan program the user starts (idle unless OpenREC records it; it refuses to load next to an
// anti-cheat). Games that were already running need a restart to be captured.
bool SetVulkanLayerRegistered(bool on, std::wstring* error = nullptr);

// Test only (selftest gcpush=1): take the handles the way games running as administrator hand them over.
extern bool g_gameCaptureForcePush;
