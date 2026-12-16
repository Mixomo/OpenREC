// Vulkan and OpenGL modes of the game-capture test game (see gc_testgame.cpp). Same image as the
// Direct3D modes: the recording is checked by the frame number drawn in the top-left corner.
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include "gc_testgame.h"

#include <vulkan/vulkan.h>

#include <cstring>

#undef CreateSemaphore   // windows.h macro; the Vulkan function table below has a member of that name

// ---- Vulkan ---------------------------------------------------------------------------------------------

namespace {

#define VK_GLOBAL(f) PFN_vk##f f = nullptr;
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr_ = nullptr;
VK_GLOBAL(CreateInstance)
#define VK_INST_FNS(X)                                                                                                       \
    X(EnumeratePhysicalDevices) X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceProperties) X(CreateDevice)     \
    X(GetDeviceProcAddr) X(CreateWin32SurfaceKHR) X(GetPhysicalDeviceSurfaceSupportKHR) X(GetPhysicalDeviceSurfaceFormatsKHR) \
    X(GetPhysicalDeviceSurfacePresentModesKHR) X(GetPhysicalDeviceSurfaceCapabilitiesKHR)
#define VK_DEV_FNS(X)                                                                                                         \
    X(GetDeviceQueue) X(CreateSwapchainKHR) X(GetSwapchainImagesKHR) X(CreateImageView) X(CreateCommandPool)                  \
    X(AllocateCommandBuffers) X(CreateFence) X(CreateSemaphore) X(WaitForFences) X(ResetFences) X(AcquireNextImageKHR)         \
    X(ResetCommandBuffer) X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier) X(CmdBeginRendering)                \
    X(CmdEndRendering) X(CmdClearAttachments) X(QueueSubmit) X(QueuePresentKHR) X(DeviceWaitIdle)
VK_INST_FNS(VK_GLOBAL)
VK_DEV_FNS(VK_GLOBAL)

void Barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags srcA, VkAccessFlags dstA,
             VkPipelineStageFlags srcS, VkPipelineStageFlags dstS) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = srcA;
    b.dstAccessMask = dstA;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    CmdPipelineBarrier(cmd, srcS, dstS, 0, 0, nullptr, 0, nullptr, 1, &b);
}

} // namespace

int RunVulkan(HWND hwnd, UINT W, UINT H, bool hdr, double fps, double seconds) {
    HMODULE lib = LoadLibraryW(L"vulkan-1.dll");
    if (!lib) return 10;
    vkGetInstanceProcAddr_ = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib, "vkGetInstanceProcAddr"));
    CreateInstance = reinterpret_cast<PFN_vkCreateInstance>(vkGetInstanceProcAddr_(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "OpenREC GC Test";
    app.apiVersion = VK_API_VERSION_1_3;
    const char* iexts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = iexts;
    VkInstance inst;
    if (CreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return 11;
#define LOAD_I(f) f = reinterpret_cast<PFN_vk##f>(vkGetInstanceProcAddr_(inst, "vk" #f));
    VK_INST_FNS(LOAD_I)

    VkWin32SurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    sci.hinstance = GetModuleHandleW(nullptr);
    sci.hwnd = hwnd;
    VkSurfaceKHR surface;
    if (CreateWin32SurfaceKHR(inst, &sci, nullptr, &surface) != VK_SUCCESS) return 12;

    uint32_t n = 0;
    EnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> pds(n);
    EnumeratePhysicalDevices(inst, &n, pds.data());
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    uint32_t family = 0;
    for (int pass = 0; pass < 2 && !pd; ++pass)   // a discrete GPU first
        for (VkPhysicalDevice p : pds) {
            VkPhysicalDeviceProperties props;
            GetPhysicalDeviceProperties(p, &props);
            if (pass == 0 && props.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) continue;
            uint32_t qn = 0;
            GetPhysicalDeviceQueueFamilyProperties(p, &qn, nullptr);
            std::vector<VkQueueFamilyProperties> qf(qn);
            GetPhysicalDeviceQueueFamilyProperties(p, &qn, qf.data());
            for (uint32_t i = 0; i < qn && !pd; ++i) {
                VkBool32 present = VK_FALSE;
                GetPhysicalDeviceSurfaceSupportKHR(p, i, surface, &present);
                if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) { pd = p; family = i; }
            }
            if (pd) break;
        }
    if (!pd) return 13;

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = VK_TRUE;
    const char* dexts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dexts;
    VkDevice dev;
    if (CreateDevice(pd, &dci, nullptr, &dev) != VK_SUCCESS) return 14;
#define LOAD_D(f) f = reinterpret_cast<PFN_vk##f>(GetDeviceProcAddr(dev, "vk" #f));
    VK_DEV_FNS(LOAD_D)
    VkQueue queue;
    GetDeviceQueue(dev, family, 0, &queue);

    // swap chain: BGRA8 sRGB (or HDR10), immediate presentation (tearing allowed, like the D3D modes)
    uint32_t fn = 0;
    GetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &fn, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fn);
    GetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &fn, formats.data());
    VkSurfaceFormatKHR fmt{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    for (const auto& f : formats)
        if (hdr && f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) fmt = f;
    uint32_t pn = 0;
    GetPhysicalDeviceSurfacePresentModesKHR(pd, surface, &pn, nullptr);
    std::vector<VkPresentModeKHR> modes(pn);
    GetPhysicalDeviceSurfacePresentModesKHR(pd, surface, &pn, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    for (auto m : modes)
        if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = m;
    VkSurfaceCapabilitiesKHR caps;
    GetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &caps);
    VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sc.surface = surface;
    sc.minImageCount = std::max(3u, caps.minImageCount);
    sc.imageFormat = fmt.format;
    sc.imageColorSpace = fmt.colorSpace;
    sc.imageExtent = caps.currentExtent.width != 0xFFFFFFFF ? caps.currentExtent : VkExtent2D{W, H};
    sc.imageArrayLayers = 1;
    sc.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sc.preTransform = caps.currentTransform;
    sc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sc.presentMode = mode;
    sc.clipped = VK_TRUE;
    VkSwapchainKHR swap;
    if (CreateSwapchainKHR(dev, &sc, nullptr, &swap) != VK_SUCCESS) return 15;
    uint32_t in = 0;
    GetSwapchainImagesKHR(dev, swap, &in, nullptr);
    std::vector<VkImage> images(in);
    GetSwapchainImagesKHR(dev, swap, &in, images.data());
    std::vector<VkImageView> views(in);
    std::vector<VkSemaphore> renderDone(in);
    VkSemaphoreCreateInfo semi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < in; ++i) {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = images[i];
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = fmt.format;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        CreateImageView(dev, &vci, nullptr, &views[i]);
        CreateSemaphore(dev, &semi, nullptr, &renderDone[i]);
    }
    constexpr int kFrames = 3;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = family;
    VkCommandPool pool;
    CreateCommandPool(dev, &pci, nullptr, &pool);
    VkCommandBuffer cmds[kFrames];
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = kFrames;
    AllocateCommandBuffers(dev, &cai, cmds);
    VkFence fences[kFrames];
    VkSemaphore acquired[kFrames];
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (int i = 0; i < kFrames; ++i) {
        CreateFence(dev, &fci, nullptr, &fences[i]);
        CreateSemaphore(dev, &semi, nullptr, &acquired[i]);
    }

    const VkExtent2D ext = sc.imageExtent;
    Limiter limiter(fps);
    for (uint64_t frame = 0; !g_quit; ++frame) {
        PumpMessages();
        if (seconds > 0 && frame >= static_cast<uint64_t>(seconds * fps)) break;
        const int f = static_cast<int>(frame % kFrames);
        WaitForFences(dev, 1, &fences[f], VK_TRUE, UINT64_MAX);
        ResetFences(dev, 1, &fences[f]);
        uint32_t idx = 0;
        if (AcquireNextImageKHR(dev, swap, UINT64_MAX, acquired[f], VK_NULL_HANDLE, &idx) < 0) break;
        VkCommandBuffer cmd = cmds[f];
        ResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        BeginCommandBuffer(cmd, &bi);
        Barrier(cmd, images[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        att.imageView = views[idx];
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, ext};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &att;
        CmdBeginRendering(cmd, &ri);
        for (const Box& b : Scene(frame, ext.width, ext.height, fmt.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT)) {
            VkClearAttachment ca{VK_IMAGE_ASPECT_COLOR_BIT, 0};
            memcpy(ca.clearValue.color.float32, b.c, sizeof(b.c));
            VkClearRect cr{};
            cr.rect = {{b.l, b.t}, {static_cast<uint32_t>(b.r - b.l), static_cast<uint32_t>(b.b - b.t)}};
            cr.layerCount = 1;
            CmdClearAttachments(cmd, 1, &ca, 1, &cr);
        }
        CmdEndRendering(cmd);
        Barrier(cmd, images[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        EndCommandBuffer(cmd);
        const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &acquired[f];
        si.pWaitDstStageMask = &stage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &renderDone[idx];
        QueueSubmit(queue, 1, &si, fences[f]);
        limiter.Wait(frame);
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &renderDone[idx];
        pi.swapchainCount = 1;
        pi.pSwapchains = &swap;
        pi.pImageIndices = &idx;
        QueuePresentKHR(queue, &pi);
    }
    DeviceWaitIdle(dev);
    return 0;   // the process exits: everything else goes with it
}

// ---- OpenGL ---------------------------------------------------------------------------------------------

#include <GL/gl.h>

namespace {
LRESULT CALLBACK DummyProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

// A pixel format through WGL_ARB_pixel_format (multisampled and / or FP16), found with a throwaway
// context on a hidden window (a window's pixel format can only be set once).
int ChooseArbFormat(HDC target, bool msaa, bool hdr) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DummyProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"OpenRecGcTestDummy";
    RegisterClassW(&wc);
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    HDC dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pfd{sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
    HGLRC ctx = wglCreateContext(dc);
    wglMakeCurrent(dc, ctx);
    using ChooseFn = BOOL(WINAPI*)(HDC, const int*, const FLOAT*, UINT, int*, UINT*);
    auto choose = reinterpret_cast<ChooseFn>(wglGetProcAddress("wglChoosePixelFormatARB"));
    int pf = 0;
    UINT n = 0;
    if (choose) {
        const int bits = hdr ? 16 : 8;
        const int attrs[] = {0x2001, 1,                        // WGL_DRAW_TO_WINDOW_ARB
                             0x2010, 1,                        // WGL_SUPPORT_OPENGL_ARB
                             0x2011, 1,                        // WGL_DOUBLE_BUFFER_ARB
                             0x2013, hdr ? 0x21A0 : 0x202B,    // WGL_PIXEL_TYPE_ARB: RGBA_FLOAT / RGBA
                             0x2015, bits, 0x2017, bits, 0x2019, bits, 0x201B, bits,   // RED / GREEN / BLUE / ALPHA bits
                             0x2041, msaa ? 1 : 0,             // WGL_SAMPLE_BUFFERS_ARB
                             0x2042, msaa ? 4 : 0,             // WGL_SAMPLES_ARB
                             0};
        if (!choose(target, attrs, nullptr, 1, &pf, &n) || !n) pf = 0;
    }
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(ctx);
    ReleaseDC(wnd, dc);
    DestroyWindow(wnd);
    return pf;
}
} // namespace

int RunOpenGL(HWND hwnd, UINT W, UINT H, bool msaa, bool hdr, double fps, double seconds) {
    HDC dc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd{sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    pfd.cAlphaBits = 8;
    int pf = 0;
    if (msaa || hdr) {
        pf = ChooseArbFormat(dc, msaa, hdr);
        if (!pf) return 22;   // the driver has no such format
        DescribePixelFormat(dc, pf, sizeof(pfd), &pfd);
    } else {
        pf = ChoosePixelFormat(dc, &pfd);
    }
    if (!pf || !SetPixelFormat(dc, pf, &pfd)) return 20;
    HGLRC ctx = wglCreateContext(dc);
    if (!ctx || !wglMakeCurrent(dc, ctx)) return 21;
    using SwapInterval = BOOL(WINAPI*)(int);
    if (auto si = reinterpret_cast<SwapInterval>(wglGetProcAddress("wglSwapIntervalEXT"))) si(0);
    Limiter limiter(fps);
    glEnable(GL_SCISSOR_TEST);
    for (uint64_t frame = 0; !g_quit; ++frame) {
        PumpMessages();
        if (seconds > 0 && frame >= static_cast<uint64_t>(seconds * fps)) break;
        for (const Box& b : Scene(frame, W, H, false)) {
            glScissor(b.l, static_cast<GLint>(H) - b.b, b.r - b.l, b.b - b.t);   // GL counts rows from the bottom
            glClearColor(b.c[0], b.c[1], b.c[2], b.c[3]);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        glFlush();
        limiter.Wait(frame);
        SwapBuffers(dc);
    }
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(ctx);
    return 0;
}
