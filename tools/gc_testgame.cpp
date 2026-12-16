// Test "game" for OpenREC's game capture (not shipped).
//   gc_testgame.exe [--d3d12 | --d3d10 | --d3d9 | --d3d9ex | --vulkan | --opengl] [--fps 150] [--seconds 0] [--hdr] [--msaa]
// A borderless window covering the primary monitor (flip model, tearing allowed: what borderless
// games do, so it gets Hardware: Independent Flip and VRR) presenting at a fixed rate. Every frame
// writes its number as 20 black/white squares (48 px, from x = 16, y = 16, bit 0 first) so a
// recording can be checked for doubled or missing frames, plus a bar moving 12 px per frame.
// --hdr: R10G10B10A2 back buffer in HDR10 (PQ) colour space. --vulkan / --opengl: those APIs
// (gc_testgame_vkgl.cpp; OpenGL --hdr: FP16 pixel format), --d3d9 / --d3d9ex / --d3d10
// (gc_testgame_d3d9_10.cpp). --msaa: 4x multisampled back buffer (D3D9, D3D10, OpenGL). Esc quits.
#include <windows.h>
#include <d3d11_1.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <shellapi.h>
#include <timeapi.h>
#include <wrl/client.h>

#include "gc_testgame.h"

#include <cmath>
#include <cwchar>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

bool g_quit = false;

namespace {
LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN && w == VK_ESCAPE) g_quit = true;
    if (m == WM_DESTROY) g_quit = true;
    return DefWindowProcW(h, m, w, l);
}
} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool d3d12 = false, hdr = false, vulkan = false, opengl = false, d3d9 = false, d3d9ex = false, d3d10 = false, msaa = false;
    double fps = 150, seconds = 0;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--d3d12") d3d12 = true;
        else if (a == L"--vulkan") vulkan = true;
        else if (a == L"--opengl") opengl = true;
        else if (a == L"--hdr") hdr = true;
        else if (a == L"--d3d9") d3d9 = true;
        else if (a == L"--d3d9ex") d3d9ex = true;
        else if (a == L"--d3d10") d3d10 = true;
        else if (a == L"--msaa") msaa = true;
        else if (a == L"--fps" && i + 1 < argc) fps = _wtof(argv[++i]);
        else if (a == L"--seconds" && i + 1 < argc) seconds = _wtof(argv[++i]);
    }
    timeBeginPeriod(1);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    const UINT W = mi.rcMonitor.right - mi.rcMonitor.left, H = mi.rcMonitor.bottom - mi.rcMonitor.top;

    WNDCLASSW wc{};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"OpenRecGcTest";
    RegisterClassW(&wc);
    const std::wstring title = std::wstring(L"OpenREC GC Test (") + (vulkan ? L"Vulkan" : opengl ? L"OpenGL" : d3d12 ? L"D3D12" : d3d10 ? L"D3D10" : d3d9ex ? L"D3D9Ex" : d3d9 ? L"D3D9" : L"D3D11") + L")";
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, title.c_str(), WS_POPUP | WS_VISIBLE, mi.rcMonitor.left, mi.rcMonitor.top, W, H,
                                nullptr, nullptr, inst, nullptr);
    SetForegroundWindow(hwnd);
    if (vulkan || opengl || d3d9 || d3d9ex || d3d10) {
        const int rc = vulkan   ? RunVulkan(hwnd, W, H, hdr, fps, seconds)
                       : opengl ? RunOpenGL(hwnd, W, H, msaa, hdr, fps, seconds)
                       : d3d10  ? RunD3D10(hwnd, W, H, msaa, fps, seconds)
                                : RunD3D9(hwnd, W, H, d3d9ex, msaa, fps, seconds);
        timeEndPeriod(1);
        return rc;
    }

    ComPtr<IDXGIFactory5> factory;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = W;
    sd.Height = H;
    sd.Format = hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc = {1, 0};
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    ComPtr<IDXGISwapChain1> sc1;
    ComPtr<IDXGISwapChain3> sc;
    // D3D11
    ComPtr<ID3D11Device> dev11;
    ComPtr<ID3D11DeviceContext> ctx11;
    ComPtr<ID3D11DeviceContext1> ctx11_1;
    // D3D12
    ComPtr<ID3D12Device> dev12;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc[3];
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    ComPtr<ID3D12Resource> buffers[3];
    ComPtr<ID3D12Fence> fence;
    uint64_t fenceValue = 0, bufferFence[3] = {};
    HANDLE fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT rtvSize = 0;

    if (d3d12) {
        if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev12)))) return 2;
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        dev12->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
        if (FAILED(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &sd, nullptr, nullptr, &sc1))) return 3;
        for (auto& a : alloc) dev12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a));
        dev12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[0].Get(), nullptr, IID_PPV_ARGS(&list));
        list->Close();
        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        dev12->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap));
        rtvSize = dev12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        dev12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    } else {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                     &dev11, nullptr, &ctx11)))
            return 2;
        ctx11.As(&ctx11_1);
        if (FAILED(factory->CreateSwapChainForHwnd(dev11.Get(), hwnd, &sd, nullptr, nullptr, &sc1))) return 3;
    }
    sc1.As(&sc);
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    if (hdr) sc->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
    if (d3d12)
        for (UINT i = 0; i < 3; ++i) {
            sc->GetBuffer(i, IID_PPV_ARGS(&buffers[i]));
            D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += i * rtvSize;
            dev12->CreateRenderTargetView(buffers[i].Get(), nullptr, h);
        }

    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER freq, start, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    const double period = freq.QuadPart / fps;
    uint64_t frame = 0;
    while (!g_quit) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (seconds > 0 && frame >= static_cast<uint64_t>(seconds * fps)) break;
        const auto boxes = Scene(frame, W, H, hdr);
        if (d3d12) {
            const UINT bi = sc->GetCurrentBackBufferIndex();
            if (fence->GetCompletedValue() < bufferFence[bi]) {
                fence->SetEventOnCompletion(bufferFence[bi], fenceEvent);
                WaitForSingleObject(fenceEvent, 1000);
            }
            alloc[bi]->Reset();
            list->Reset(alloc[bi].Get(), nullptr);
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = buffers[bi].Get();
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            list->ResourceBarrier(1, &b);
            D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += bi * rtvSize;
            for (const Box& x : boxes) {
                D3D12_RECT r{x.l, x.t, x.r, x.b};
                list->ClearRenderTargetView(h, x.c, 1, &r);
            }
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            list->ResourceBarrier(1, &b);
            list->Close();
            ID3D12CommandList* lists[] = {list.Get()};
            queue->ExecuteCommandLists(1, lists);
            queue->Signal(fence.Get(), ++fenceValue);
            bufferFence[bi] = fenceValue;
        } else {
            ComPtr<ID3D11Texture2D> bb;
            sc->GetBuffer(0, IID_PPV_ARGS(&bb));
            ComPtr<ID3D11RenderTargetView> rtv;
            dev11->CreateRenderTargetView(bb.Get(), nullptr, &rtv);
            for (const Box& x : boxes) {
                D3D11_RECT r{x.l, x.t, x.r, x.b};
                ctx11_1->ClearView(rtv.Get(), x.c, &r, 1);
            }
        }
        // fixed-rate limiter (QPC): high-resolution timer, then a short spin
        const double due = start.QuadPart + (frame + 1) * period;
        QueryPerformanceCounter(&now);
        const double waitMs = (due - now.QuadPart) * 1000.0 / freq.QuadPart;
        if (waitMs > 1.5 && timer) {
            LARGE_INTEGER d;
            d.QuadPart = -static_cast<LONGLONG>((waitMs - 1.0) * 10000.0);
            SetWaitableTimer(timer, &d, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 1000);
        }
        do { QueryPerformanceCounter(&now); } while (now.QuadPart < due);
        if (now.QuadPart - due > 4 * period) start.QuadPart = static_cast<LONGLONG>(now.QuadPart - (frame + 1) * period);   // hitch: re-anchor
        sc->Present(0, DXGI_PRESENT_ALLOW_TEARING);
        ++frame;
    }
    if (d3d12 && fence) {
        queue->Signal(fence.Get(), ++fenceValue);
        fence->SetEventOnCompletion(fenceValue, fenceEvent);
        WaitForSingleObject(fenceEvent, 2000);
    }
    timeEndPeriod(1);
    return 0;
}
