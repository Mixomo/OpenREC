#include "game_capture.h"

#include "game_capture_shared.h"
#include "i18n.h"

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <string>
#include <vector>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace {

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p = path;
    return p.substr(0, p.find_last_of(L'\\') + 1);
}

bool FileExists(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool DirExists(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// Is the process 32-bit (WOW64, or any process on 32-bit Windows)?
bool Is32Bit(HANDLE proc) {
    USHORT procMachine = 0, nativeMachine = 0;
    using Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
    if (auto fn = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2"))) {
        if (fn(proc, &procMachine, &nativeMachine))
            return procMachine != IMAGE_FILE_MACHINE_UNKNOWN || nativeMachine == IMAGE_FILE_MACHINE_I386;
    }
    BOOL wow = FALSE;
    IsWow64Process(proc, &wow);
    return wow || sizeof(void*) == 4;
}

// Anti-cheat modules / services that scan for (or ban) foreign DLLs in the game.
const wchar_t* const kAntiCheatModules[] = {
    L"easyanticheat", L"eac_launcher", L"beclient", L"battleye", L"vgk", L"vanguard", L"faceit", L"xigncode", L"x3.xem",
    L"npggnt", L"gameguard", L"pnkbstr", L"punkbuster", L"anticheatexpert", L"ace-base", L"ace-ats", L"mhyprot",
    L"equ8", L"nprotect", L"ricochet", L"randgrid", L"hackshield", L"wellbia", L"xhunter", L"eaanticheat", L"javelin",
};
const wchar_t* const kAntiCheatProcesses[] = {
    L"easyanticheat.exe", L"easyanticheat_eos.exe", L"beservice.exe", L"beservice_x64.exe", L"vgc.exe", L"faceitservice.exe",
    L"faceit.exe", L"gameguard.exe", L"gamemon.des", L"ucldr_battlegrounds_gl.exe", L"eaanticheat.gameservice.exe",
    L"anticheatexpert.exe", L"sguard64.exe", L"zakynthos.exe", L"xxd-0.xem",
};

// Frame generation that presents through its own swap chain (XeSS-FG, DLSS-G, FSR frame generation): it
// draws the generated frames into the real back buffers from its own GPU work, and copying those from the
// hook has crashed the GPU (MMU fault, Xid 13). Window capture records the generated frames anyway.
const wchar_t* const kFrameGenModules[] = {
    L"libxess_fg.dll", L"sl.dlss_g.dll", L"nvngx_dlssg.dll", L"ffx_frameinterpolation_x64.dll",
    L"amd_fidelityfx_framegeneration_dx12.dll",
};

bool MatchesAny(const std::wstring& lowerName, const wchar_t* const* list, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (lowerName.find(list[i]) != std::wstring::npos) return true;
    return false;
}

constexpr char kShader[] = R"(
Texture2D<float4> src : register(t0);
cbuffer C : register(b0) { uint mode; uint3 pad; };
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float3 PqToNits(float3 e) {
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    float3 p = pow(saturate(e), 1.0 / m2);
    return pow(max(p - c1, 0) / (c2 - c3 * p), 1.0 / m1) * 10000.0;
}
float4 ps(float4 pos : SV_Position) : SV_Target {
    float4 c = src.Load(int3(pos.xy, 0));
    if (mode == 1) {   // HDR10 (PQ, BT.2020) -> scRGB (linear BT.709, 1.0 = 80 nits)
        const float3x3 m = { 1.6605, -0.5876, -0.0728,
                            -0.1246,  1.1329, -0.0083,
                            -0.0182, -0.1006,  1.1187 };
        c.rgb = mul(m, PqToNits(c.rgb) / 80.0);
    }
    return float4(c.rgb, 1);
}
)";


bool Alive(HANDLE proc) {
    DWORD code = 0;
    return !GetExitCodeProcess(proc, &code) || code == STILL_ACTIVE;
}

// Runs the injector; `elevated`: through UAC (the game runs as administrator).
DWORD RunInjector(const std::wstring& helper, const std::wstring& args, bool elevated, std::wstring& error) {
    HANDLE proc = nullptr;
    if (elevated) {
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        sei.lpVerb = L"runas";
        sei.lpFile = helper.c_str();
        sei.lpParameters = args.c_str();
        sei.nShow = SW_HIDE;
        if (!ShellExecuteExW(&sei) || !sei.hProcess) {
            error = GetLastError() == ERROR_CANCELLED
                        ? trw(L"el juego se ejecuta como administrador y se canceló el permiso (UAC) para cargar el hook",
                              L"the game runs as administrator and the permission (UAC) to load the hook was cancelled")
                        : trw(L"no se pudo ejecutar el inyector como administrador", L"could not run the injector as administrator");
            return 99;
        }
        proc = sei.hProcess;
    } else {
        std::wstring cmd = L"\"" + helper + L"\" " + args;
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(helper.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            error = trw(L"no se pudo ejecutar el inyector", L"could not run the injector");
            return 99;
        }
        CloseHandle(pi.hThread);
        proc = pi.hProcess;
    }
    DWORD rc = 99;
    if (WaitForSingleObject(proc, elevated ? 120000 : 15000) == WAIT_OBJECT_0) GetExitCodeProcess(proc, &rc);
    CloseHandle(proc);
    return rc;
}

// Lower-case names of the modules loaded in a process (empty when it cannot be read).
std::vector<std::wstring> ModuleNames(DWORD pid) {
    std::vector<std::wstring> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return out;
    MODULEENTRY32W me{sizeof(me)};
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) out.push_back(Lower(me.szModule));
    CloseHandle(snap);
    return out;
}

class GameCapture : public CaptureSource {
public:
    ~GameCapture() override {
        if (hdr_) {
            hdr_->stop = 1;   // the hook releases its textures at the next Present
            UnmapViewOfFile(hdr_);
        }
        if (map_) CloseHandle(map_);
        if (event_) CloseHandle(event_);
        if (fenceEvent_) CloseHandle(fenceEvent_);
        if (process_) CloseHandle(process_);
    }

    bool Init(ID3D11Device* dev, HWND hwnd, bool displayHdr, bool allowFrameGen, std::wstring& error, LUID* gameLuid) {
        dev_ = dev;
        dev->GetImmediateContext(&ctx_);
        if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&dev5_))) || FAILED(ctx_.As(&ctx4_))) {
            error = trw(L"Hace falta Direct3D 11.4 (Windows 10 1703)", L"Direct3D 11.4 (Windows 10 1703) needed");
            return false;
        }
        GetWindowThreadProcessId(hwnd, &pid_);
        error = GameCaptureBlocker(pid_, allowFrameGen);
        if (!error.empty()) return false;
        process_ = OpenProcess(PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid_);
        if (process_ && g_gameCaptureForcePush) push_ = true;   // test: the path of games running as administrator
        if (!process_) {
            // A game running as administrator: injected through UAC, and the hook hands its handles over.
            process_ = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid_);
            push_ = true;
        }
        if (!process_) {
            error = trw(L"no se puede abrir el proceso del juego (¿protegido?)", L"cannot open the game's process (protected?)");
            return false;
        }
        const bool game32 = Is32Bit(process_);
        const std::wstring dir = ExeDir();
        const std::wstring dll = dir + (game32 ? L"openrec-hook32.dll" : L"openrec-hook64.dll");
        const std::wstring helper = dir + (game32 ? L"openrec-inject32.exe" : L"openrec-inject64.exe");
        if (!FileExists(dll) || !FileExists(helper)) {
            error = std::wstring(trw(L"faltan ", L"missing ")) + (game32 ? L"openrec-hook32.dll / openrec-inject32.exe" : L"openrec-hook64.dll / openrec-inject64.exe") +
                    trw(L" junto a OpenREC.exe", L" next to OpenREC.exe");
            return false;
        }

        // What the game has loaded: a Vulkan game is only captured when the layer came in at its start.
        bool usesVulkan = false, hookLoaded = false;
        for (const std::wstring& m : ModuleNames(pid_)) {
            if (m == L"vulkan-1.dll") usesVulkan = true;
            if (m == L"openrec-hook64.dll" || m == L"openrec-hook32.dll") hookLoaded = true;
        }

        wchar_t name[64];
        gc::MappingName(name, 64, pid_);
        map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(gc::Header), name);
        const bool existed = map_ && GetLastError() == ERROR_ALREADY_EXISTS;
        if (map_) hdr_ = static_cast<gc::Header*>(MapViewOfFile(map_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(gc::Header)));
        gc::FrameEventName(name, 64, pid_);
        event_ = CreateEventW(nullptr, FALSE, FALSE, name);
        if (!hdr_ || !event_) { error = trw(L"falló la memoria compartida", L"shared memory failed"); return false; }
        gc::Header& h = *hdr_;
        if (!existed || h.magic != gc::kMagic || h.version != gc::kVersion) {
            if (existed && h.magic == gc::kMagic && h.version != gc::kVersion) {
                error = trw(L"el juego tiene cargado el hook de otra versión de OpenREC; reinicia el juego",
                            L"the game has another OpenREC version's hook loaded; restart the game");
                return false;
            }
            ZeroMemory(&h, sizeof(h));
            h.magic = gc::kMagic;
            h.version = gc::kVersion;
            h.colorSpace = 0xFFFFFFFF;
        }
        h.wantPush = 0;
        MemoryBarrier();
        if (h.pushGeneration != h.pushAck) {   // a set nobody took: ours from an earlier recording, close it
            if (h.consumerPid == GetCurrentProcessId()) ClosePushed();
            h.pushAck = h.pushGeneration;
        }
        h.wantPush = push_ ? 1 : 0;
        h.consumerPid = GetCurrentProcessId();
        h.targetHwnd = reinterpret_cast<uintptr_t>(GetAncestor(hwnd, GA_ROOT));
        h.heartbeat = GetTickCount64();
        h.stop = 0;
        MemoryBarrier();
        session_ = h.session + 1;
        h.session = session_;

        // The hook keeps the mapping open: if it existed, the hook is already in the game.
        if (!existed) {
            std::wstring injErr;
            const DWORD rc = RunInjector(helper, std::to_wstring(pid_) + L" \"" + dll + L"\"", push_, injErr);
            if (!injErr.empty()) { error = injErr; return false; }
            if (rc != 0) {
                error = rc == 2 ? trw(L"el juego no deja abrir su proceso (¿administrador o protegido?)",
                                      L"the game's process cannot be opened (administrator or protected?)")
                      : rc == 5 ? trw(L"el juego rechazó cargar el hook (¿anti-cheat?)", L"the game refused to load the hook (anti-cheat?)")
                                : std::wstring(trw(L"la inyección falló (código ", L"injection failed (code ")) + std::to_wstring(rc) + L")";
                return false;
            }
        }

        // First frame: the hook answers at the game's next Present of this window.
        const ULONGLONG deadline = GetTickCount64() + 4000;
        for (;;) {
            h.heartbeat = GetTickCount64();
            if (h.hookSession == session_ && h.state == gc::kFailed) {
                error = std::wstring(trw(L"hook: ", L"hook: ")) + h.error;
                return false;
            }
            if (h.hookSession == session_ && h.state == gc::kCapturing && h.generation) break;
            if (!Alive(process_)) { error = trw(L"el juego se cerró", L"the game closed"); return false; }
            if (GetTickCount64() > deadline) {
                if (usesVulkan && !hookLoaded)
                    error = trw(L"juego Vulkan abierto antes que OpenREC (o antes de activar «Captura de juego»): ciérralo y "
                                L"vuelve a abrirlo con OpenREC abierto (la capa de Vulkan de OpenREC se carga al iniciar el juego)",
                                L"Vulkan game started before OpenREC (or before \"Game capture\" was turned on): close it and start it "
                                L"again with OpenREC open (OpenREC's Vulkan layer is loaded when the game starts)");
                else
                    error = h.presents == 0
                                ? trw(L"el juego no presentó ningún fotograma por DXGI, OpenGL ni Vulkan",
                                      L"the game presented no frame through DXGI, OpenGL or Vulkan")
                                : trw(L"ningún fotograma de esa ventana (¿el juego está en pausa?)",
                                      L"no frame for that window (is the game paused?)");
                return false;
            }
            Sleep(5);
        }
        if (!OpenGeneration(error, gameLuid)) return false;
        api_ = h.api;

        // Output format: HDR sources become FP16 scRGB (what the recorder expects for HDR), SDR ones BGRA8.
        const UINT fmt = h.format;
        const UINT cs = h.colorSpace;
        mode_ = 0;
        bool fp16 = fmt == DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM &&
            (cs == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 || (cs == 0xFFFFFFFF && displayHdr))) {
            fp16 = true;
            mode_ = 1;
        }
        hdrSource_ = fp16;
        const UINT w = std::max<UINT>(2, srcW_) & ~1u;
        const UINT hgt = std::max<UINT>(2, srcH_) & ~1u;
        if (!EnsureLatest(dev, w, hgt, fp16 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM) ||
            FAILED(dev->CreateRenderTargetView(latest_.Get(), nullptr, &rtv_))) {
            error = trw(L"No se pudo crear la textura de captura de juego", L"Could not create the game capture texture");
            return false;
        }
        if (!CreateShaders(error)) return false;
        const float black[4] = {0, 0, 0, 1};
        ctx_->ClearRenderTargetView(rtv_.Get(), black);
        bool lost = false;
        Acquire(lost);
        return true;
    }

    bool Acquire(bool& lost) override {
        gc::Header& h = *hdr_;
        h.heartbeat = GetTickCount64();
        if (!Alive(process_) || h.hookSession != session_ || h.state == gc::kFailed ||
            h.state == gc::kIdle) {
            lost = true;
            return false;
        }
        const uint64_t frames = h.frames;
        PushTimes(frames);
        if (frames == consumed_) return false;
        if (h.generation != generation_) {
            if (push_ && h.pushGeneration == h.pushAck) return false;   // the new handles are not here yet
            std::wstring err;
            if (!OpenGeneration(err, nullptr)) return false;
        }
        const uint32_t slot = h.latestSlot % gc::kSlots;
        const uint64_t value = h.slotFence[slot];
        if (!value || !srv_[slot]) return false;
        // The game's copy into that slot must be done. Never a GPU-side Wait on the hook's fence: a value
        // that never comes (the game hangs, a driver reset, a broken hook) would stall OpenREC's GPU queue,
        // and with it the encoder and the preview. A bounded CPU wait instead: on timeout this frame is
        // skipped (the previous image stays), and a fence stuck for seconds ends the capture.
        if (fence_->GetCompletedValue() < value) {
            if (!fenceEvent_) fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            ResetEvent(fenceEvent_);
            if (FAILED(fence_->SetEventOnCompletion(value, fenceEvent_)) || WaitForSingleObject(fenceEvent_, kFenceWaitMs) != WAIT_OBJECT_0) {
                const ULONGLONG now = GetTickCount64();
                if (!stuckSince_) stuckSince_ = now;
                if (now - stuckSince_ > kFenceStuckMs) {
                    lostReason_ = trw(L"El juego dejó de completar sus fotogramas en la GPU (¿se colgó o se reinició el driver?).",
                                      L"The game stopped completing its frames on the GPU (did it hang, or the driver reset?).");
                    lost = true;
                }
                return false;
            }
        }
        stuckSince_ = 0;
        consumed_ = frames;
        if (const int64_t q = h.slotQpc[slot]) {
            LARGE_INTEGER f;
            QueryPerformanceFrequency(&f);
            latestTime_ = static_cast<int64_t>(q * (10'000'000.0 / f.QuadPart));
        }

        const UINT w = std::min(srcW_, width_), hh = std::min(srcH_, height_);
        if (srcW_ != lastW_ || srcH_ != lastH_) {   // resized: no stale pixels around the new image
            const float black[4] = {0, 0, 0, 1};
            ctx_->ClearRenderTargetView(rtv_.Get(), black);
            lastW_ = srcW_;
            lastH_ = srcH_;
        }
        D3D11_VIEWPORT vp{0, 0, static_cast<float>(w), static_cast<float>(hh), 0, 1};
        ctx_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
        ctx_->RSSetViewports(1, &vp);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx_->IASetInputLayout(nullptr);
        ctx_->VSSetShader(vs_.Get(), nullptr, 0);
        ctx_->PSSetShader(ps_.Get(), nullptr, 0);
        ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
        ctx_->PSSetShaderResources(0, 1, srv_[slot].GetAddressOf());
        ctx_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx_->RSSetState(nullptr);
        ctx_->Draw(3, 0);
        ID3D11ShaderResourceView* none = nullptr;
        ctx_->PSSetShaderResources(0, 1, &none);
        ctx_->OMSetRenderTargets(0, nullptr, nullptr);
        return true;
    }

    HANDLE FrameEvent() const override { return event_; }
    std::wstring LostReason() const override { return lostReason_; }
    std::wstring Describe() const override { return ApiName() + (hdrSource_ ? L", HDR" : L""); }

private:
    std::wstring ApiName() const {
        switch (api_) {
        case gc::kApiD3D12: return L"Direct3D 12";
        case gc::kApiD3D10: return L"Direct3D 10";
        case gc::kApiD3D9: return L"Direct3D 9";
        case gc::kApiD3D9Ex: return L"Direct3D 9Ex";
        case gc::kApiVulkan: return L"Vulkan";
        case gc::kApiOpenGL: return L"OpenGL";
        default: return L"Direct3D 11";
        }
    }

private:
    void PushTimes(uint64_t frames) {
        if (frames < timesDone_) timesDone_ = 0;
        if (frames - timesDone_ > gc::kTimes - 8) timesDone_ = frames - (gc::kTimes - 8);
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        for (; timesDone_ < frames; ++timesDone_)
            PushFrameTime(static_cast<int64_t>(hdr_->times[timesDone_ % gc::kTimes] * (10'000'000.0 / f.QuadPart)));
    }

    // Pushed handles nobody will use (they live in this process).
    void ClosePushed() {
        gc::Header& h = *hdr_;
        if (h.pushedFence) CloseHandle(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(h.pushedFence)));
        for (uint32_t i = 0; i < gc::kSlots; ++i)
            if (h.pushedSlot[i]) CloseHandle(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(h.pushedSlot[i])));
    }

    // Opens the hook's current textures and fence: duplicated out of the game process, or (game running as
    // administrator) pushed into this one by the hook.
    bool OpenGeneration(std::wstring& error, LUID* gameLuid) {
        gc::Header& h = *hdr_;
        for (int attempt = 0; attempt < (push_ ? 200 : 20); ++attempt) {
            if (push_) {
                if (h.pushGeneration == h.pushAck) {   // nothing new yet
                    Sleep(5);
                    continue;
                }
                MemoryBarrier();
                if (h.pushGeneration != h.generation) {   // superseded: drop it, the hook pushes the newer one
                    ClosePushed();
                    h.pushAck = h.pushGeneration;
                    continue;
                }
            }
            const uint32_t gen = h.generation;
            MemoryBarrier();
            const LUID luid{h.luidLow, h.luidHigh};
            uint64_t fenceH = h.fenceHandle;
            uint64_t slotH[gc::kSlots];
            for (uint32_t i = 0; i < gc::kSlots; ++i) slotH[i] = h.slotHandle[i];
            const UINT w = h.width, hh = h.height;

            ComPtr<IDXGIDevice> dx;
            ComPtr<IDXGIAdapter> ad;
            DXGI_ADAPTER_DESC ourDesc{};
            if (SUCCEEDED(dev_.As(&dx)) && SUCCEEDED(dx->GetAdapter(&ad))) ad->GetDesc(&ourDesc);
            if (ourDesc.AdapterLuid.LowPart != luid.LowPart || ourDesc.AdapterLuid.HighPart != luid.HighPart) {
                if (gameLuid) *gameLuid = luid;
                error = trw(L"el juego usa otra GPU", L"the game renders on another GPU");
                return false;
            }
            auto dup = [&](uint64_t v) -> HANDLE {
                HANDLE out = nullptr;
                if (push_) return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(v));   // already ours (closed after opening)
                if (!v || !DuplicateHandle(process_, reinterpret_cast<HANDLE>(static_cast<uintptr_t>(v)), GetCurrentProcess(), &out, 0,
                                           FALSE, DUPLICATE_SAME_ACCESS))
                    return nullptr;
                return out;
            };
            if (push_) {
                fenceH = h.pushedFence;
                for (uint32_t i = 0; i < gc::kSlots; ++i) slotH[i] = h.pushedSlot[i];
            }
            ComPtr<ID3D11Fence> fence;
            ComPtr<ID3D11Texture2D> tex[gc::kSlots];
            ComPtr<ID3D11ShaderResourceView> srv[gc::kSlots];
            bool ok = true;
            if (HANDLE fh = dup(fenceH)) {
                ok = SUCCEEDED(dev5_->OpenSharedFence(fh, IID_PPV_ARGS(&fence)));
                CloseHandle(fh);
            } else {
                ok = false;
            }
            for (uint32_t i = 0; ok && i < gc::kSlots; ++i) {
                HANDLE th = dup(slotH[i]);
                ok = th && SUCCEEDED(dev5_->OpenSharedResource1(th, IID_PPV_ARGS(&tex[i]))) &&
                     SUCCEEDED(dev_->CreateShaderResourceView(tex[i].Get(), nullptr, &srv[i]));
                if (th) CloseHandle(th);
            }
            MemoryBarrier();
            if (push_) h.pushAck = h.pushGeneration;   // taken (and closed): the hook may push the next set
            if (h.generation != gen) continue;   // recreated while opening: try again
            if (!ok) {
                error = trw(L"no se pudieron abrir las texturas compartidas del juego", L"could not open the game's shared textures");
                return false;
            }
            fence_ = fence;
            for (uint32_t i = 0; i < gc::kSlots; ++i) {
                tex_[i] = tex[i];
                srv_[i] = srv[i];
            }
            generation_ = gen;
            srcW_ = w;
            srcH_ = hh;
            return true;
        }
        error = trw(L"el juego cambia de tamaño sin parar", L"the game keeps resizing");
        return false;
    }

    bool CreateShaders(std::wstring& error) {
        ComPtr<ID3DBlob> vsb, psb, err;
        if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "gamecap", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &err)) ||
            FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "gamecap", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &err)) ||
            FAILED(dev_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_)) ||
            FAILED(dev_->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_))) {
            error = trw(L"Falló el shader de captura de juego", L"game capture shader failed");
            return false;
        }
        const UINT c[4] = {mode_, 0, 0, 0};
        D3D11_BUFFER_DESC bd{sizeof(c), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA sd{c, 0, 0};
        if (FAILED(dev_->CreateBuffer(&bd, &sd, &cb_))) { error = trw(L"Falló la configuración de la captura de juego", L"game capture constants failed"); return false; }
        return true;
    }

    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11Device5> dev5_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11DeviceContext4> ctx4_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11Fence> fence_;
    ComPtr<ID3D11Texture2D> tex_[gc::kSlots];
    ComPtr<ID3D11ShaderResourceView> srv_[gc::kSlots];
    HANDLE map_ = nullptr, event_ = nullptr, process_ = nullptr;
    gc::Header* hdr_ = nullptr;
    uint32_t session_ = 0, generation_ = 0, api_ = 0;
    UINT mode_ = 0, srcW_ = 0, srcH_ = 0, lastW_ = 0, lastH_ = 0;
    uint64_t consumed_ = 0, timesDone_ = 0;
    bool push_ = false;
    static constexpr DWORD kFenceWaitMs = 50;          // longer than a frame of any game worth recording
    static constexpr ULONGLONG kFenceStuckMs = 3000;
    HANDLE fenceEvent_ = nullptr;
    ULONGLONG stuckSince_ = 0;
    std::wstring lostReason_;
    bool hdrSource_ = false;   // game runs as administrator: the hook pushes its handles
};

} // namespace

std::wstring GameCaptureBlocker(DWORD pid, bool allowFrameGen) {
    // the game's own folder: anti-cheat ships next to the executable
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, path, &n)) {
            std::wstring dir = path;
            dir = dir.substr(0, dir.find_last_of(L'\\') + 1);
            for (const wchar_t* sub : {L"EasyAntiCheat", L"BattlEye", L"..\\EasyAntiCheat", L"..\\BattlEye", L"..\\..\\EasyAntiCheat"})
                if (DirExists(dir + sub))
                    return std::wstring(trw(L"anti-cheat detectado (", L"anti-cheat detected (")) + sub + L")";
        }
        CloseHandle(h);
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W me{sizeof(me)};
        for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
            const std::wstring m = Lower(me.szModule);
            if (MatchesAny(m, kAntiCheatModules, std::size(kAntiCheatModules))) {
                CloseHandle(snap);
                return std::wstring(trw(L"anti-cheat detectado (", L"anti-cheat detected (")) + me.szModule + L")";
            }
            for (const wchar_t* fg : kFrameGenModules)
                if (!allowFrameGen && m == fg) {
                    CloseHandle(snap);
                    return std::wstring(trw(L"el juego usa generación de fotogramas (", L"the game uses frame generation (")) + me.szModule +
                           trw(L"), que la captura de juego no puede copiar de forma segura",
                               L"), which game capture cannot copy safely");
                }
        }
        CloseHandle(snap);
    }
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{sizeof(pe)};
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
            const std::wstring p = Lower(pe.szExeFile);
            if (MatchesAny(p, kAntiCheatProcesses, std::size(kAntiCheatProcesses))) {
                CloseHandle(snap);
                return std::wstring(trw(L"anti-cheat en ejecución (", L"anti-cheat running (")) + pe.szExeFile + L")";
            }
        }
        CloseHandle(snap);
    }
    return L"";
}

std::unique_ptr<CaptureSource> CreateGameCapture(ID3D11Device* dev, HWND hwnd, bool displayHdr, bool allowFrameGen, std::wstring& error,
                                                 LUID* gameLuid) {
    if (!IsWindow(hwnd)) { error = trw(L"la ventana del juego ya no existe", L"the game window is gone"); return nullptr; }
    auto c = std::make_unique<GameCapture>();
    if (!c->Init(dev, hwnd, displayHdr, allowFrameGen, error, gameLuid)) return nullptr;
    return c;
}

namespace {
constexpr wchar_t kLayersKey[] = L"SOFTWARE\\Khronos\\Vulkan\\ImplicitLayers";

std::string Utf8(const std::wstring& w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), static_cast<int>(s.size()), nullptr, nullptr);
    if (!s.empty()) s.pop_back();
    return s;
}

bool WriteFileUtf8(const std::wstring& path, const std::string& text) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size();
    CloseHandle(f);
    return ok;
}
} // namespace

bool SetVulkanLayerRegistered(bool on, std::wstring* error) {
    HKEY key = nullptr;
    if (!on && RegOpenKeyExW(HKEY_CURRENT_USER, kLayersKey, 0, KEY_READ | KEY_WRITE, &key) != ERROR_SUCCESS) return true;   // nothing there
    if (on && RegCreateKeyExW(HKEY_CURRENT_USER, kLayersKey, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        if (error) *error = L"registry";
        return false;
    }
    // Remove every OpenREC manifest (this copy's and any other's), then add this copy's when turning on.
    std::vector<std::wstring> stale;
    for (DWORD i = 0;; ++i) {
        wchar_t name[1024];
        DWORD len = 1024;
        if (RegEnumValueW(key, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        const std::wstring lower = Lower(name);
        if (lower.find(L"openrec-vk-layer") != std::wstring::npos) stale.push_back(name);
    }
    for (const auto& v : stale) RegDeleteValueW(key, v.c_str());
    bool ok = true;
    if (on) {
        const std::wstring dir = ExeDir();
        for (const wchar_t* bits : {L"64", L"32"}) {
            const std::wstring dll = dir + L"openrec-hook" + bits + L".dll";
            if (!FileExists(dll)) continue;
            std::wstring escaped;
            for (wchar_t c : dll) escaped += c == L'\\' ? std::wstring(L"\\\\") : std::wstring(1, c);
            const std::string json =
                "{\n  \"file_format_version\": \"1.2.1\",\n  \"layer\": {\n"
                "    \"name\": \"VK_LAYER_OPENREC_game_capture_" + Utf8(bits) + "\",\n"
                "    \"type\": \"GLOBAL\",\n"
                "    \"library_path\": \"" + Utf8(escaped) + "\",\n"
                "    \"library_arch\": \"" + Utf8(bits) + "\",\n"
                "    \"api_version\": \"1.3.0\",\n"
                "    \"implementation_version\": \"1\",\n"
                "    \"description\": \"OpenREC game capture (idle unless OpenREC records this program)\",\n"
                "    \"functions\": { \"vkNegotiateLoaderLayerInterfaceVersion\": \"vkNegotiateLoaderLayerInterfaceVersion\" },\n"
                "    \"disable_environment\": { \"DISABLE_OPENREC_VULKAN_LAYER\": \"1\" }\n  }\n}\n";
            // next to the DLLs; a read-only folder falls back to %LOCALAPPDATA%\OpenREC
            std::wstring manifest = dir + L"openrec-vk-layer" + bits + L".json";
            if (!WriteFileUtf8(manifest, json)) {
                wchar_t local[MAX_PATH];
                if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) { ok = false; continue; }
                const std::wstring alt = std::wstring(local) + L"\\OpenREC";
                CreateDirectoryW(alt.c_str(), nullptr);
                manifest = alt + L"\\openrec-vk-layer" + bits + L".json";
                if (!WriteFileUtf8(manifest, json)) { ok = false; continue; }
            }
            const DWORD zero = 0;
            if (RegSetValueExW(key, manifest.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&zero), sizeof(zero)) != ERROR_SUCCESS)
                ok = false;
        }
    }
    RegCloseKey(key);
    if (!ok && error) *error = trw(L"no se pudo registrar la capa Vulkan", L"could not register the Vulkan layer");
    return ok;
}

bool g_gameCaptureForcePush = false;
