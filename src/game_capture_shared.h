// Shared memory layout between OpenREC (consumer) and openrec-hook{64,32}.dll (producer, loaded in
// the game). Plain C types only: the 32-bit hook and the 64-bit OpenREC (or the reverse) share it.
//
//   Local\OpenREC_GC_<pid>         file mapping with this Header (created by OpenREC; the hook keeps
//                                  it open for as long as the game runs, so a later recording finds it
//                                  and does not inject again)
//   Local\OpenREC_GC_Frame_<pid>   auto-reset event the hook sets after each copied Present
//
// The hook copies each Present's back buffer into one of kSlots textures it shares as NT handles,
// then signals a shared fence with that frame's number. OpenREC duplicates the handles out of the
// game process, waits for the fence value on the GPU, and copies the newest slot.
#pragma once

#include <cstdint>
#include <stdio.h>

namespace gc {

constexpr uint32_t kMagic = 0x4347524F;   // "ORGC"
constexpr uint32_t kVersion = 1;
constexpr uint32_t kSlots = 4;
constexpr uint32_t kTimes = 256;           // ring of Present times (telemetry)

// Header::api
constexpr uint32_t kApiD3D11 = 11, kApiD3D12 = 12, kApiVulkan = 3, kApiOpenGL = 4, kApiD3D9 = 9, kApiD3D9Ex = 90, kApiD3D10 = 10;

enum ProducerState : uint32_t {
    kIdle = 0,        // not capturing
    kWaiting = 1,     // active, waiting for a Present of the target window
    kCapturing = 2,   // frames are being copied
    kFailed = 3,      // error[] says why
};

#pragma pack(push, 8)
struct Header {
    uint32_t magic;
    uint32_t version;

    // ---- written by OpenREC ----
    uint32_t consumerPid;
    volatile uint32_t session;     // bumped by OpenREC for every capture: the hook recreates its textures
    volatile uint32_t stop;        // 1: release everything and go idle
    uint32_t pad0;
    volatile uint64_t heartbeat;   // OpenREC's GetTickCount64(); the hook goes idle when it is 3 s old
    uint64_t targetHwnd;           // top-level window to capture (0: any swap chain)

    // ---- written by the hook ----
    volatile uint32_t state;       // ProducerState
    volatile uint32_t hookSession; // the session the fields below belong to
    volatile uint32_t generation;  // bumped when the textures / fence are recreated (size or format change)
    uint32_t api;                  // kApi*
    uint32_t width, height;
    uint32_t format;               // DXGI_FORMAT of the slots (that of the back buffer)
    uint32_t colorSpace;           // DXGI_COLOR_SPACE_TYPE set by the game, 0xFFFFFFFF = never set
    uint32_t luidLow;
    int32_t luidHigh;
    uint64_t fenceHandle;          // NT handles in the game process
    uint64_t slotHandle[kSlots];
    volatile uint64_t slotFence[kSlots];   // fence value reached once that slot holds its frame
    volatile int64_t slotQpc[kSlots];      // QPC of the Present that slot holds
    volatile uint32_t latestSlot;
    uint32_t pad1;
    volatile uint64_t frames;      // frames copied in this session
    volatile uint64_t presents;    // Presents seen (all swap chains)
    volatile int64_t times[kTimes];   // QPC of copied Presents, ring indexed by frames % kTimes
    wchar_t error[160];

    // ---- handle push (appended: an older hook still loaded in a game simply never pushes) ----
    // OpenREC cannot duplicate handles out of a game running as administrator; then it sets wantPush
    // and the hook duplicates the current generation's handles into OpenREC's process itself. One set
    // is outstanding at a time: the hook pushes again only after OpenREC acknowledged (and closed) the last.
    volatile uint32_t wantPush;          // OpenREC: 1 = push the handles
    volatile uint32_t pushGeneration;    // hook: generation of the handles in pushed*
    volatile uint32_t pushAck;           // OpenREC: last pushGeneration it took
    uint32_t pad2;
    uint64_t pushedFence;                // handles valid in OpenREC's process
    uint64_t pushedSlot[kSlots];
};
#pragma pack(pop)

inline void MappingName(wchar_t* out, size_t n, uint32_t pid) { _snwprintf_s(out, n, _TRUNCATE, L"Local\\OpenREC_GC_%u", pid); }
inline void FrameEventName(wchar_t* out, size_t n, uint32_t pid) { _snwprintf_s(out, n, _TRUNCATE, L"Local\\OpenREC_GC_Frame_%u", pid); }

} // namespace gc

