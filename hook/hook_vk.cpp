// Vulkan path: the hook DLL is also an implicit Vulkan layer (OpenREC registers its manifest for the
// current user while "Game capture" is on), so it is loaded when a Vulkan game creates its instance.
// A layer sees everything a late injection cannot: the device and its queue families, the swap chain
// images (it adds TRANSFER_SRC to their usage) and VK_KHR_external_memory_win32 (it enables it), which
// imports the D3D11 textures shared with OpenREC as Vulkan images.
//
// vkQueuePresentKHR: a copy of the presented image into the next shared texture is submitted on the
// present queue, waiting on the game's semaphores; the present then waits on ours. A worker thread
// waits for the copy's fence and signals the shared D3D11 fence that OpenREC waits on.
// While nothing is recorded the layer only passes calls through (and polls for OpenREC twice a second).
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include "hook_common.h"

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <condition_variable>
#include <cstring>
#include <deque>
#include <thread>
#include <unordered_map>
#include <vector>

namespace hk {
namespace {

template <class T> void* Key(T handle) { return *reinterpret_cast<void**>(handle); }

struct Inst {
    VkInstance handle = VK_NULL_HANDLE;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkDestroyInstance DestroyInstance = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties EnumerateDeviceExtensionProperties = nullptr;
    PFN_vkGetPhysicalDeviceProperties2 GetPhysicalDeviceProperties2 = nullptr;
    PFN_vkCreateWin32SurfaceKHR CreateWin32SurfaceKHR = nullptr;
    PFN_vkDestroySurfaceKHR DestroySurfaceKHR = nullptr;
    bool v11 = false;   // instance API 1.1+: external memory is core
};

struct Dev {
    VkDevice handle = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    Inst* inst = nullptr;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    PFN_vkSetDeviceLoaderData setLoaderData = nullptr;
    bool canCapture = false;   // external memory enabled
    LUID luid{};
    bool luidValid = false;
    uint32_t vendorId = 0;
    std::vector<VkSemaphore> graveyard;   // semaphores maybe still waited on by a present: freed with the device
    // Capture resources whose last copy was still on the GPU when the capture ended: freed once their fences
    // pass (checked at a present) or with the device, never waited for on the game's present.
    struct Leftover {
        std::vector<VkFence> fences;
        std::vector<VkImage> images;
        std::vector<VkDeviceMemory> memory;
        VkCommandPool pool = VK_NULL_HANDLE;
    };
    std::vector<Leftover> leftovers;
#define DEV_FN(name) PFN_vk##name name = nullptr;
#define DEV_FNS                                                                                                                  \
    DEV_FN(DestroyDevice) DEV_FN(GetDeviceQueue) DEV_FN(GetDeviceQueue2) DEV_FN(CreateSwapchainKHR) DEV_FN(DestroySwapchainKHR)  \
    DEV_FN(GetSwapchainImagesKHR) DEV_FN(QueuePresentKHR) DEV_FN(QueueSubmit) DEV_FN(CreateCommandPool) DEV_FN(DestroyCommandPool) \
    DEV_FN(AllocateCommandBuffers) DEV_FN(BeginCommandBuffer) DEV_FN(EndCommandBuffer) DEV_FN(ResetCommandBuffer)                   \
    DEV_FN(CmdPipelineBarrier) DEV_FN(CmdCopyImage) DEV_FN(CreateFence) DEV_FN(DestroyFence) DEV_FN(WaitForFences)                 \
    DEV_FN(ResetFences) DEV_FN(GetFenceStatus) DEV_FN(CreateSemaphore) DEV_FN(DestroySemaphore) DEV_FN(CreateImage)               \
    DEV_FN(DestroyImage) DEV_FN(GetImageMemoryRequirements) DEV_FN(AllocateMemory) DEV_FN(FreeMemory) DEV_FN(BindImageMemory)      \
    DEV_FN(GetMemoryWin32HandlePropertiesKHR)
    DEV_FNS
#undef DEV_FN
};

struct Swap {
    Dev* dev = nullptr;
    HWND hwnd = nullptr;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    bool transferSrc = false;
};

struct QueueInfo { Dev* dev; uint32_t family; };

std::mutex g_mapMutex;   // the maps below
std::unordered_map<void*, Inst*> g_insts;   // by dispatch key (instance and its physical devices)
std::unordered_map<void*, Dev*> g_devs;     // by dispatch key
std::unordered_map<VkQueue, QueueInfo> g_queues;
std::unordered_map<VkSwapchainKHR, Swap> g_swaps;
std::unordered_map<VkSurfaceKHR, HWND> g_surfaces;

Inst* FindInst(void* key) {
    std::lock_guard<std::mutex> lock(g_mapMutex);
    auto it = g_insts.find(key);
    return it == g_insts.end() ? nullptr : it->second;
}
Dev* FindDev(void* key) {
    std::lock_guard<std::mutex> lock(g_mapMutex);
    auto it = g_devs.find(key);
    return it == g_devs.end() ? nullptr : it->second;
}

// ---- capture state ------------------------------------------------------------------------------------

struct Capture {
    Dev* dev = nullptr;
    VkSwapchainKHR swap = VK_NULL_HANDLE;
    uint32_t family = ~0u;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    ComPtr<ID3D11Device> d3d;
    D11Set d11;
    VkCommandPool pool = VK_NULL_HANDLE;
    struct Slot {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore sem = VK_NULL_HANDLE;
    } slot[gc::kSlots];
    uint32_t next = 0;
} g_cap;

// worker: copy finished -> shared fence signalled -> frame published
struct Job { uint32_t slot; VkFence fence; uint32_t epoch; };
std::mutex g_jobMutex;
std::condition_variable g_jobCv, g_idleCv;
std::deque<Job> g_jobs;
bool g_busy = false;
uint32_t g_epoch = 0;
std::once_flag g_workerOnce;

void Worker() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(g_jobMutex);
            g_jobCv.wait(lock, [] { return !g_jobs.empty(); });
            job = g_jobs.front();
            g_jobs.pop_front();
            if (job.epoch != g_epoch) continue;
            g_busy = true;
        }
        Dev* d = g_cap.dev;
        if (d && d->WaitForFences(d->handle, 1, &job.fence, VK_TRUE, 2'000'000'000ull) == VK_SUCCESS && g_cap.d11) {
            g_cap.d11.ctx->Signal(g_cap.d11.fence.Get(), ++g_cap.d11.value);   // the copy is complete: no GPU wait
            g_cap.d11.ctx->Flush();
            FrameDone(job.slot, g_cap.d11.value);
        }
        {
            std::lock_guard<std::mutex> lock(g_jobMutex);
            g_busy = false;
        }
        g_idleCv.notify_all();
    }
}

// Vulkan swap chain format -> the shared texture's DXGI format and the Vulkan view of it.
bool MapFormat(VkFormat f, DXGI_FORMAT& dxgi, VkFormat& vk) {
    switch (f) {
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB: dxgi = DXGI_FORMAT_B8G8R8A8_UNORM; vk = VK_FORMAT_B8G8R8A8_UNORM; return true;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB: dxgi = DXGI_FORMAT_R8G8B8A8_UNORM; vk = VK_FORMAT_R8G8B8A8_UNORM; return true;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: dxgi = DXGI_FORMAT_R10G10B10A2_UNORM; vk = f; return true;
    case VK_FORMAT_R16G16B16A16_SFLOAT: dxgi = DXGI_FORMAT_R16G16B16A16_FLOAT; vk = f; return true;
    default: return false;
    }
}

std::atomic<bool> g_anyLeftovers{false};

// Frees the leftovers whose fences have passed (wait: up to 10 s for them, the device is going away; past
// that they are leaked rather than freed under the GPU). With g_mutex held.
void FreeLeftovers(Dev* d, bool wait) {
    for (auto it = d->leftovers.begin(); it != d->leftovers.end();) {
        auto& l = *it;
        const VkResult r = l.fences.empty() ? VK_SUCCESS
                                            : d->WaitForFences(d->handle, static_cast<uint32_t>(l.fences.size()), l.fences.data(), VK_TRUE,
                                                               wait ? 10'000'000'000ull : 0);
        if (r != VK_SUCCESS && !wait) { ++it; continue; }
        if (r == VK_SUCCESS) {
            for (VkFence f : l.fences) d->DestroyFence(d->handle, f, nullptr);
            for (VkImage i : l.images) d->DestroyImage(d->handle, i, nullptr);
            for (VkDeviceMemory m : l.memory) d->FreeMemory(d->handle, m, nullptr);
            if (l.pool) d->DestroyCommandPool(d->handle, l.pool, nullptr);
        }
        it = d->leftovers.erase(it);
    }
}

// wait: the game is destroying the swap chain or the device (it waits for its GPU work there too), so our
// copies may be waited for; otherwise (end of a recording, at a Present) whatever is still on the GPU is
// left to FreeLeftovers.
void DestroyCapture(bool wait) {
    {
        std::unique_lock<std::mutex> lock(g_jobMutex);
        g_jobs.clear();
        ++g_epoch;
        g_idleCv.wait_for(lock, std::chrono::seconds(3), [] { return !g_busy; });
    }
    if (Dev* d = g_cap.dev) {
        // Copies still on the GPU must finish before their images and command buffers go.
        Dev::Leftover l;
        for (auto& s : g_cap.slot) {
            if (s.sem) d->graveyard.push_back(s.sem);
            if (s.fence) l.fences.push_back(s.fence);
            if (s.image) l.images.push_back(s.image);
            if (s.memory) l.memory.push_back(s.memory);
        }
        l.pool = g_cap.pool;   // frees the command buffers
        d->leftovers.push_back(std::move(l));
        FreeLeftovers(d, wait);
        if (!d->leftovers.empty()) g_anyLeftovers = true;
    }
    ReleaseD11Set(g_cap.d11);
    g_cap = Capture{};
    SetHolding(Path::Vk, false);
}

bool ImportSlot(Dev* d, uint32_t i, VkFormat vkFormat) {
    auto& s = g_cap.slot[i];
    VkExternalMemoryImageCreateInfo emi{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &emi};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = vkFormat;
    ici.extent = {g_cap.extent.width, g_cap.extent.height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (d->CreateImage(d->handle, &ici, nullptr, &s.image) != VK_SUCCESS) return false;
    VkMemoryWin32HandlePropertiesKHR hp{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    if (d->GetMemoryWin32HandlePropertiesKHR(d->handle, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, g_cap.d11.texHandle[i], &hp) !=
        VK_SUCCESS)
        hp.memoryTypeBits = ~0u;
    VkMemoryRequirements req{};
    d->GetImageMemoryRequirements(d->handle, s.image, &req);
    const uint32_t bits = req.memoryTypeBits & hp.memoryTypeBits;
    if (!bits) return false;
    uint32_t type = 0;
    while (!(bits & (1u << type))) ++type;
    VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = s.image;
    VkImportMemoryWin32HandleInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &ded};
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    imp.handle = g_cap.d11.texHandle[i];   // NT handle: Vulkan does not take ownership
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    if (d->AllocateMemory(d->handle, &mai, nullptr, &s.memory) != VK_SUCCESS) return false;
    return d->BindImageMemory(d->handle, s.image, s.memory, 0) == VK_SUCCESS;
}

bool Setup(Dev* d, VkSwapchainKHR swap, const Swap& sw, uint32_t family) {
    DestroyCapture(false);
    std::call_once(g_workerOnce, [] { std::thread(Worker).detach(); });
    DXGI_FORMAT dxgi;
    VkFormat vkFormat;
    if (!MapFormat(sw.format, dxgi, vkFormat)) { SetError(L"Vulkan: unsupported swap chain format"); return false; }
    if (!sw.transferSrc) { SetError(L"Vulkan: the swap chain images cannot be copied"); return false; }
    g_cap.dev = d;
    g_cap.swap = swap;
    g_cap.family = family;
    g_cap.format = sw.format;
    g_cap.extent = sw.extent;
    SetHolding(Path::Vk, true);
    g_cap.d3d = CreateDeviceOn(d->luidValid ? &d->luid : nullptr, d->vendorId);
    if (!g_cap.d3d || !CreateD11Set(g_cap.d3d.Get(), sw.extent.width, sw.extent.height, dxgi, g_cap.d11)) {
        SetError(L"Vulkan: could not create the shared textures");
        return false;
    }
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = family;
    if (d->CreateCommandPool(d->handle, &pci, nullptr, &g_cap.pool) != VK_SUCCESS) return false;
    for (uint32_t i = 0; i < gc::kSlots; ++i) {
        auto& s = g_cap.slot[i];
        if (!ImportSlot(d, i, vkFormat)) { SetError(L"Vulkan: could not import the shared textures"); return false; }
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = g_cap.pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        if (d->AllocateCommandBuffers(d->handle, &cai, &s.cmd) != VK_SUCCESS) return false;
        if (d->setLoaderData) d->setLoaderData(d->handle, s.cmd);   // dispatchable object made by a layer
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (d->CreateFence(d->handle, &fci, nullptr, &s.fence) != VK_SUCCESS ||
            d->CreateSemaphore(d->handle, &sci, nullptr, &s.sem) != VK_SUCCESS)
            return false;
    }
    SetColorSpace(sw.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT       ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                  : sw.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                           : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    Publish(gc::kApiVulkan, g_cap.d11);
    return true;
}

// Records and submits the copy; returns the semaphore the present must wait on (null: not captured).
VkSemaphore CopyFrame(VkQueue queue, const Swap& sw, uint32_t imageIndex, const VkPresentInfoKHR* info) {
    Dev* d = g_cap.dev;
    const uint32_t slot = g_cap.next;
    auto& s = g_cap.slot[slot];
    if (imageIndex >= sw.images.size() || d->GetFenceStatus(d->handle, s.fence) != VK_SUCCESS) return VK_NULL_HANDLE;
    g_cap.next = (g_cap.next + 1) % gc::kSlots;
    d->ResetCommandBuffer(s.cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (d->BeginCommandBuffer(s.cmd, &bi) != VK_SUCCESS) return VK_NULL_HANDLE;
    const VkImage src = sw.images[imageIndex];
    VkImageMemoryBarrier b[2]{};
    for (auto& x : b) {
        x.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        x.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        x.srcQueueFamilyIndex = x.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    }
    b[0].image = src;
    b[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b[0].oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    b[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b[1].image = s.image;   // acquired from Direct3D (external), previous contents discarded
    b[1].srcAccessMask = 0;
    b[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    b[1].dstQueueFamilyIndex = g_cap.family;
    d->CmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
    VkImageCopy region{};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {g_cap.extent.width, g_cap.extent.height, 1};
    d->CmdCopyImage(s.cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    b[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b[0].dstAccessMask = 0;
    b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b[0].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    b[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b[1].dstAccessMask = 0;
    b[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b[1].srcQueueFamilyIndex = g_cap.family;   // released back to Direct3D
    b[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    d->CmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
    if (d->EndCommandBuffer(s.cmd) != VK_SUCCESS) return VK_NULL_HANDLE;

    std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = info->waitSemaphoreCount;   // the game's "rendering done" semaphores ...
    si.pWaitSemaphores = info->pWaitSemaphores;
    si.pWaitDstStageMask = stages.data();
    si.commandBufferCount = 1;
    si.pCommandBuffers = &s.cmd;
    si.signalSemaphoreCount = 1;                        // ... become ours, which the present waits on
    si.pSignalSemaphores = &s.sem;
    d->ResetFences(d->handle, 1, &s.fence);
    t_inside = true;
    const VkResult r = d->QueueSubmit(queue, 1, &si, s.fence);
    t_inside = false;
    if (r != VK_SUCCESS) {
        VkSubmitInfo empty{VK_STRUCTURE_TYPE_SUBMIT_INFO};   // keep the fence usable
        d->QueueSubmit(queue, 1, &empty, s.fence);
        return VK_NULL_HANDLE;
    }
    {
        std::lock_guard<std::mutex> lock(g_jobMutex);
        g_jobs.push_back({slot, s.fence, g_epoch});
    }
    g_jobCv.notify_one();
    return s.sem;
}

// ---- layer entry points --------------------------------------------------------------------------------

VKAPI_ATTR VkResult VKAPI_CALL Layer_QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info) {
    QueueInfo qi{};
    {
        std::lock_guard<std::mutex> lock(g_mapMutex);
        auto it = g_queues.find(queue);
        if (it != g_queues.end()) qi = it->second;
    }
    Dev* d = qi.dev ? qi.dev : FindDev(Key(queue));
    if (!d) return VK_ERROR_DEVICE_LOST;
    PollStart();
    if (g_anyLeftovers.load(std::memory_order_relaxed)) {   // an ended capture's resources the GPU is now done with
        std::lock_guard<std::mutex> lock(g_mutex);
        FreeLeftovers(d, false);
        g_anyLeftovers = !d->leftovers.empty();
    }
    if (!g_hdr || t_inside || !d->canCapture || !qi.dev) return d->QueuePresentKHR(queue, info);
    g_hdr->presents = g_hdr->presents + 1;
    if (Idle()) return d->QueuePresentKHR(queue, info);

    VkSemaphore wait = VK_NULL_HANDLE;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (uint32_t i = 0; i < info->swapchainCount && !wait; ++i) {
            Swap sw;
            {
                std::lock_guard<std::mutex> mlock(g_mapMutex);
                auto it = g_swaps.find(info->pSwapchains[i]);
                if (it == g_swaps.end()) continue;
                sw = it->second;
            }
            if (!Admit(Path::Vk, reinterpret_cast<void*>(info->pSwapchains[i]), sw.hwnd)) continue;
            if (g_cap.dev != d || g_cap.swap != info->pSwapchains[i] || g_cap.family != qi.family || g_cap.format != sw.format ||
                g_cap.extent.width != sw.extent.width || g_cap.extent.height != sw.extent.height || !g_cap.d11)
                if (!Setup(d, info->pSwapchains[i], sw, qi.family)) { DestroyCapture(false); break; }
            wait = CopyFrame(queue, sw, info->pImageIndices[i], info);
        }
    }
    if (!wait) return d->QueuePresentKHR(queue, info);
    VkPresentInfoKHR pi = *info;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &wait;
    return d->QueuePresentKHR(queue, &pi);
}

VKAPI_ATTR void VKAPI_CALL Layer_GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue* queue) {
    Dev* d = FindDev(Key(device));
    d->GetDeviceQueue(device, family, index, queue);
    if (*queue) {
        std::lock_guard<std::mutex> lock(g_mapMutex);
        g_queues[*queue] = {d, family};
    }
}

VKAPI_ATTR void VKAPI_CALL Layer_GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* qi, VkQueue* queue) {
    Dev* d = FindDev(Key(device));
    d->GetDeviceQueue2(device, qi, queue);
    if (*queue) {
        std::lock_guard<std::mutex> lock(g_mapMutex);
        g_queues[*queue] = {d, qi->queueFamilyIndex};
    }
}

VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* ci, const VkAllocationCallbacks* alloc,
                                                        VkSwapchainKHR* swap) {
    Dev* d = FindDev(Key(device));
    VkSwapchainCreateInfoKHR c = *ci;
    c.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;   // so the presented image can be copied
    bool transferSrc = true;
    VkResult r = d->CreateSwapchainKHR(device, &c, alloc, swap);
    if (r != VK_SUCCESS) {
        transferSrc = (ci->imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
        r = d->CreateSwapchainKHR(device, ci, alloc, swap);
    }
    if (r != VK_SUCCESS) return r;
    Swap sw;
    sw.dev = d;
    sw.format = ci->imageFormat;
    sw.colorSpace = ci->imageColorSpace;
    sw.extent = ci->imageExtent;
    sw.transferSrc = transferSrc;
    uint32_t n = 0;
    d->GetSwapchainImagesKHR(device, *swap, &n, nullptr);
    sw.images.resize(n);
    d->GetSwapchainImagesKHR(device, *swap, &n, sw.images.data());
    std::lock_guard<std::mutex> lock(g_mapMutex);
    auto it = g_surfaces.find(ci->surface);
    sw.hwnd = it == g_surfaces.end() ? nullptr : it->second;
    g_swaps[*swap] = std::move(sw);
    return r;
}

VKAPI_ATTR void VKAPI_CALL Layer_DestroySwapchainKHR(VkDevice device, VkSwapchainKHR swap, const VkAllocationCallbacks* alloc) {
    Dev* d = FindDev(Key(device));
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (swap && g_cap.swap == swap) DestroyCapture(true);
    }
    {
        std::lock_guard<std::mutex> lock(g_mapMutex);
        g_swaps.erase(swap);
    }
    d->DestroySwapchainKHR(device, swap, alloc);
}

VKAPI_ATTR void VKAPI_CALL Layer_DestroyDevice(VkDevice device, const VkAllocationCallbacks* alloc) {
    Dev* d = FindDev(Key(device));
    if (!d) return;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_cap.dev == d) DestroyCapture(true);
        FreeLeftovers(d, true);
    }
    for (VkSemaphore s : d->graveyard) d->DestroySemaphore(device, s, nullptr);
    {
        std::lock_guard<std::mutex> lock(g_mapMutex);
        for (auto it = g_queues.begin(); it != g_queues.end();) it = it->second.dev == d ? g_queues.erase(it) : std::next(it);
        for (auto it = g_swaps.begin(); it != g_swaps.end();) it = it->second.dev == d ? g_swaps.erase(it) : std::next(it);
        g_devs.erase(Key(device));
    }
    const PFN_vkDestroyDevice destroy = d->DestroyDevice;
    delete d;
    destroy(device, alloc);
}

bool HasExtension(Inst* in, VkPhysicalDevice phys, const char* name) {
    uint32_t n = 0;
    if (!in->EnumerateDeviceExtensionProperties || in->EnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> props(n);
    in->EnumerateDeviceExtensionProperties(phys, nullptr, &n, props.data());
    for (const auto& p : props)
        if (strcmp(p.extensionName, name) == 0) return true;
    return false;
}

VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo* ci, const VkAllocationCallbacks* alloc,
                                                  VkDevice* device) {
    Inst* in = FindInst(Key(phys));
    auto* link = const_cast<VkLayerDeviceCreateInfo*>(static_cast<const VkLayerDeviceCreateInfo*>(ci->pNext));
    while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
        link = const_cast<VkLayerDeviceCreateInfo*>(static_cast<const VkLayerDeviceCreateInfo*>(link->pNext));
    if (!in || !link) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkSetDeviceLoaderData setLoaderData = nullptr;
    for (auto* cb = static_cast<const VkLayerDeviceCreateInfo*>(ci->pNext); cb; cb = static_cast<const VkLayerDeviceCreateInfo*>(cb->pNext))
        if (cb->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && cb->function == VK_LOADER_DATA_CALLBACK)
            setLoaderData = cb->u.pfnSetDeviceLoaderData;
    const PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    const PFN_vkGetDeviceProcAddr gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = reinterpret_cast<PFN_vkCreateDevice>(gipa(in->handle, "vkCreateDevice"));

    // + VK_KHR_external_memory_win32 (imports the D3D11 textures shared with OpenREC)
    std::vector<const char*> exts(ci->ppEnabledExtensionNames, ci->ppEnabledExtensionNames + ci->enabledExtensionCount);
    bool added = false, have = false;
    for (const char* e : exts)
        if (strcmp(e, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME) == 0) have = true;
    if (!have && in->v11 && HasExtension(in, phys, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME)) {
        exts.push_back(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
        added = true;
    }
    VkDeviceCreateInfo dci = *ci;
    dci.enabledExtensionCount = static_cast<uint32_t>(exts.size());
    dci.ppEnabledExtensionNames = exts.data();
    VkResult r = create(phys, &dci, alloc, device);
    if (r != VK_SUCCESS && added) {
        added = false;
        r = create(phys, ci, alloc, device);
    }
    if (r != VK_SUCCESS) return r;

    Dev* d = new Dev;
    d->handle = *device;
    d->phys = phys;
    d->inst = in;
    d->gdpa = gdpa;
    d->setLoaderData = setLoaderData;
    d->canCapture = in->v11 && (added || have);
#define DEV_FN(name) d->name = reinterpret_cast<PFN_vk##name>(gdpa(*device, "vk" #name));
    DEV_FNS
#undef DEV_FN
    if (!d->GetMemoryWin32HandlePropertiesKHR || !d->QueueSubmit || !d->CreateImage) d->canCapture = false;
    if (in->GetPhysicalDeviceProperties2) {
        VkPhysicalDeviceIDProperties idp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &idp};
        in->GetPhysicalDeviceProperties2(phys, &p2);
        d->vendorId = p2.properties.vendorID;
        if (idp.deviceLUIDValid) {
            memcpy(&d->luid, idp.deviceLUID, sizeof(LUID));
            d->luidValid = true;
        }
    }
    std::lock_guard<std::mutex> lock(g_mapMutex);
    g_devs[Key(*device)] = d;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateWin32SurfaceKHR(VkInstance instance, const VkWin32SurfaceCreateInfoKHR* ci,
                                                           const VkAllocationCallbacks* alloc, VkSurfaceKHR* surface) {
    Inst* in = FindInst(Key(instance));
    const VkResult r = in->CreateWin32SurfaceKHR(instance, ci, alloc, surface);
    if (r == VK_SUCCESS) {
        std::lock_guard<std::mutex> lock(g_mapMutex);
        g_surfaces[*surface] = ci->hwnd;
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL Layer_DestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface, const VkAllocationCallbacks* alloc) {
    Inst* in = FindInst(Key(instance));
    {
        std::lock_guard<std::mutex> lock(g_mapMutex);
        g_surfaces.erase(surface);
    }
    in->DestroySurfaceKHR(instance, surface, alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateInstance(const VkInstanceCreateInfo* ci, const VkAllocationCallbacks* alloc, VkInstance* instance) {
    auto* link = const_cast<VkLayerInstanceCreateInfo*>(static_cast<const VkLayerInstanceCreateInfo*>(ci->pNext));
    while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
        link = const_cast<VkLayerInstanceCreateInfo*>(static_cast<const VkLayerInstanceCreateInfo*>(link->pNext));
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    const PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));

    // Vulkan 1.0 programs get a 1.1 instance (external memory and the device LUID are core there).
    VkInstanceCreateInfo c = *ci;
    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    if (ci->pApplicationInfo) ai = *ci->pApplicationInfo;
    uint32_t api = ai.apiVersion ? ai.apiVersion : VK_API_VERSION_1_0;
    if (api < VK_API_VERSION_1_1) {
        auto enumVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
        uint32_t loaderVersion = VK_API_VERSION_1_0;
        if (enumVersion && enumVersion(&loaderVersion) == VK_SUCCESS && loaderVersion >= VK_API_VERSION_1_1) {
            ai.apiVersion = api = VK_API_VERSION_1_1;
            c.pApplicationInfo = &ai;
        }
    }
    VkResult r = create(&c, alloc, instance);
    if (r != VK_SUCCESS && c.pApplicationInfo != ci->pApplicationInfo) {
        api = VK_API_VERSION_1_0;
        r = create(ci, alloc, instance);
    }
    if (r != VK_SUCCESS) return r;
    Inst* in = new Inst;
    in->handle = *instance;
    in->gipa = gipa;
    in->v11 = api >= VK_API_VERSION_1_1;
    in->DestroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(gipa(*instance, "vkDestroyInstance"));
    in->EnumerateDeviceExtensionProperties =
        reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(gipa(*instance, "vkEnumerateDeviceExtensionProperties"));
    if (in->v11) in->GetPhysicalDeviceProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(*instance, "vkGetPhysicalDeviceProperties2"));
    in->CreateWin32SurfaceKHR = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(gipa(*instance, "vkCreateWin32SurfaceKHR"));
    in->DestroySurfaceKHR = reinterpret_cast<PFN_vkDestroySurfaceKHR>(gipa(*instance, "vkDestroySurfaceKHR"));
    std::lock_guard<std::mutex> lock(g_mapMutex);
    g_insts[Key(*instance)] = in;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL Layer_DestroyInstance(VkInstance instance, const VkAllocationCallbacks* alloc) {
    if (!instance) return;
    Inst* in = FindInst(Key(instance));
    if (!in) return;
    {
        std::lock_guard<std::mutex> lock(g_mapMutex);
        g_insts.erase(Key(instance));
    }
    const PFN_vkDestroyInstance destroy = in->DestroyInstance;
    delete in;
    destroy(instance, alloc);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Layer_GetDeviceProcAddr(VkDevice device, const char* name);

PFN_vkVoidFunction DeviceIntercept(const char* name) {
#define HOOK(fn) if (strcmp(name, "vk" #fn) == 0) return reinterpret_cast<PFN_vkVoidFunction>(&Layer_##fn);
    HOOK(GetDeviceProcAddr) HOOK(DestroyDevice) HOOK(GetDeviceQueue) HOOK(GetDeviceQueue2) HOOK(CreateSwapchainKHR)
    HOOK(DestroySwapchainKHR) HOOK(QueuePresentKHR)
#undef HOOK
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Layer_GetDeviceProcAddr(VkDevice device, const char* name) {
    if (PFN_vkVoidFunction f = DeviceIntercept(name)) return f;
    Dev* d = device ? FindDev(Key(device)) : nullptr;
    return d ? d->gdpa(device, name) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Layer_GetInstanceProcAddr(VkInstance instance, const char* name) {
#define HOOK(fn) if (strcmp(name, "vk" #fn) == 0) return reinterpret_cast<PFN_vkVoidFunction>(&Layer_##fn);
    HOOK(GetInstanceProcAddr) HOOK(CreateInstance) HOOK(DestroyInstance) HOOK(CreateDevice) HOOK(CreateWin32SurfaceKHR)
    HOOK(DestroySurfaceKHR)
#undef HOOK
    if (PFN_vkVoidFunction f = DeviceIntercept(name)) return f;
    Inst* in = instance ? FindInst(Key(instance)) : nullptr;
    return in ? in->gipa(instance, name) : nullptr;
}

} // namespace

void ReleaseVk() { DestroyCapture(false); }

} // namespace hk

// Exported undecorated through hook.def (the 32-bit build would otherwise decorate the stdcall name).
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* p) {
    if (!p || p->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) return VK_ERROR_INITIALIZATION_FAILED;
    if (p->loaderLayerInterfaceVersion >= 2) {
        p->pfnGetInstanceProcAddr = hk::Layer_GetInstanceProcAddr;
        p->pfnGetDeviceProcAddr = hk::Layer_GetDeviceProcAddr;
        p->pfnGetPhysicalDeviceProcAddr = nullptr;
    }
    if (p->loaderLayerInterfaceVersion > 2) p->loaderLayerInterfaceVersion = 2;
    return VK_SUCCESS;
}
