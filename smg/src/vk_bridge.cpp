// SPDX-License-Identifier: GPL-3.0-or-later
// Forwards the guest's Vulkan calls to the host driver. Guest pointers are host pointers and both ABIs are LP64, so
// structures and handles pass unchanged and integer arguments can be moved from the guest registers into a host call.
// Handled by hand: what differs between a Switch and a desktop (surface, extensions, pipeline cache) and what would hand
// guest code pointers to the host (allocation callbacks, debug chains).
#include "vk_bridge.h"
#include "pad.h"
#include "picker.h"

#include <dlfcn.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nxrecomp/ctx.h>

#include "nxrt/dispatch.h"
#include "nxrt/gfx_tuning.h"
#include "nxrt/module.h"

namespace smg::vk {
namespace {

#define VLOG(...) do { std::fprintf(stderr, "vk: " __VA_ARGS__); std::fputc('\n', stderr); std::fflush(stderr); } while (0)
constexpr const char* kViSurface = "VK_NN_vi_surface";

PFN_vkGetInstanceProcAddr g_gipa = nullptr;
std::atomic<VkInstance> g_instance{nullptr};
SDL_Window* g_window = nullptr;

constexpr std::size_t kSlots = 768;
struct Slot {
    std::string name;
    std::atomic<void*> host{nullptr};
    std::atomic<bool> seen{false};
    uint64_t thunk = 0;
};
std::array<Slot, kSlots> g_slots;
std::size_t g_used = 0;
std::mutex g_slot_mu;

void* host_proc(const char* name) {
    VkInstance inst = g_instance.load();
    void* p = reinterpret_cast<void*>(g_gipa(inst, name));
    if (!p && inst) p = reinterpret_cast<void*>(g_gipa(nullptr, name));
    return p;
}
template <class F> F host(const char* name) { return reinterpret_cast<F>(host_proc(name)); }

template <class T> T* arg_ptr(Ctx* c, int i) { return reinterpret_cast<T*>(static_cast<uintptr_t>(c->x[i])); }
void ret(Ctx* c, VkResult r) { c->x[0] = static_cast<uint32_t>(r); }

// which argument is `const VkAllocationCallbacks*` (its members are guest code, so the host gets null)
int allocator_arg(const std::string& n) {
    if (n.rfind("vkCreate", 0) == 0) {
        if (n == "vkCreateInstance") return 1;
        if (n == "vkCreateGraphicsPipelines" || n == "vkCreateComputePipelines") return 4;
        return 2;
    }
    if (n.rfind("vkDestroy", 0) == 0) return (n == "vkDestroyInstance" || n == "vkDestroyDevice") ? 1 : 2;
    if (n == "vkAllocateMemory" || n == "vkFreeMemory") return 2;
    return -1;
}

// -- hand-written entry points ------------------------------------------------------------------------------------
uint64_t thunk_for(const char* name);

void get_proc_addr(Ctx* c) {
    const char* name = arg_ptr<const char>(c, 1);
    c->x[0] = (name && host_proc(name)) || (name && !std::strcmp(name, "vkCreateViSurfaceNN")) ? thunk_for(name) : 0;
    if (!c->x[0]) VLOG("not available on the host: %s", name ? name : "(null)");
}

void enumerate_instance_extensions(Ctx* c) {
    auto fn = host<PFN_vkEnumerateInstanceExtensionProperties>("vkEnumerateInstanceExtensionProperties");
    uint32_t n = 0;
    fn(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> v(n);
    fn(nullptr, &n, v.data());
    VkExtensionProperties vi{};
    std::strcpy(vi.extensionName, kViSurface);
    vi.specVersion = 1;
    v.push_back(vi);
    uint32_t* count = arg_ptr<uint32_t>(c, 1);
    auto* out = arg_ptr<VkExtensionProperties>(c, 2);
    if (!out) { *count = static_cast<uint32_t>(v.size()); return ret(c, VK_SUCCESS); }
    const uint32_t m = std::min<uint32_t>(*count, v.size());
    std::memcpy(out, v.data(), m * sizeof(v[0]));
    *count = m;
    ret(c, m < v.size() ? VK_INCOMPLETE : VK_SUCCESS);
}

void create_instance(Ctx* c) {
    VkInstanceCreateInfo ci = *arg_ptr<const VkInstanceCreateInfo>(c, 0);
    std::vector<const char*> ext;
    for (uint32_t i = 0; i < ci.enabledExtensionCount; i++) {
        const char* e = ci.ppEnabledExtensionNames[i];
        VLOG("instance extension wanted: %s", e);
        if (std::strcmp(e, kViSurface) && std::strcmp(e, VK_KHR_SURFACE_EXTENSION_NAME) && std::strncmp(e, "VK_EXT_debug", 12))
            ext.push_back(e);
    }
    uint32_t n = 0;
    const char* const* sdl = SDL_Vulkan_GetInstanceExtensions(&n);
    ext.insert(ext.end(), sdl, sdl + n);
    ci.pNext = nullptr;
    ci.enabledLayerCount = 0;
    ci.enabledExtensionCount = static_cast<uint32_t>(ext.size());
    ci.ppEnabledExtensionNames = ext.data();
    VkInstance inst = nullptr;
    const VkResult r = host<PFN_vkCreateInstance>("vkCreateInstance")(&ci, nullptr, &inst);
    VLOG("vkCreateInstance -> %d", r);
    if (r == VK_SUCCESS) {
        g_instance = inst;
        *arg_ptr<VkInstance>(c, 2) = inst;
    }
    ret(c, r);
}

// In gameplay the game draws into the top left part of its 1920x1080 images (dynamic resolution, 1632x912 and others) and
// has the console's display stretch that part over the screen: nn::vi::SetLayerCrop. The desktop swapchain has no crop,
// so the part is stretched over the whole image here, just before it is shown. All of this runs on the presenting thread.
struct Stretch {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::vector<VkImage> images;
    VkImage copy = VK_NULL_HANDLE;   // a blit cannot read and write the same image
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    struct PerImage {
        VkCommandBuffer cb;
        VkFence done;
        VkSemaphore ready;
        VkBuffer panel;   // the list of picker.h, when one is open
        VkDeviceMemory panel_memory;
        uint32_t* mapped;
        uint64_t version;
    };
    std::vector<uint32_t> panel;
    uint64_t panel_version = 0;
    std::vector<PerImage> per;
} g_stretch;
std::atomic<int32_t> g_crop[4];   // x, y, width, height; width 0: no crop

#define VKF(name) host<PFN_##name>(#name)

void set_layer_crop(Ctx* c) {   // nn::vi::SetLayerCrop(Layer*, x, y, width, height)
    for (int i = 0; i < 4; i++) g_crop[i] = static_cast<int32_t>(c->x[i + 1]);
    c->x[0] = 0;
}

void drop_stretch() {
    Stretch& t = g_stretch;
    if (!t.device) return;
    if (t.pool) VKF(vkDeviceWaitIdle)(t.device);
    for (const auto& i : t.per) {
        VKF(vkDestroyFence)(t.device, i.done, nullptr);
        VKF(vkDestroySemaphore)(t.device, i.ready, nullptr);
        if (i.panel) VKF(vkDestroyBuffer)(t.device, i.panel, nullptr);
        if (i.panel_memory) VKF(vkFreeMemory)(t.device, i.panel_memory, nullptr);
    }
    t.per.clear();
    if (t.pool) VKF(vkDestroyCommandPool)(t.device, t.pool, nullptr);
    if (t.copy) VKF(vkDestroyImage)(t.device, t.copy, nullptr);
    if (t.memory) VKF(vkFreeMemory)(t.device, t.memory, nullptr);
    t.pool = VK_NULL_HANDLE;
    t.copy = VK_NULL_HANDLE;
    t.memory = VK_NULL_HANDLE;
}

uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags wanted) {
    VkPhysicalDeviceMemoryProperties mem{};
    VKF(vkGetPhysicalDeviceMemoryProperties)(g_stretch.physical, &mem);
    for (uint32_t i = 0; i < mem.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & wanted) == wanted) return i;
    return UINT32_MAX;
}

// a host-visible buffer for one picture of the list, made when a list first opens
bool make_panel(Stretch::PerImage& p) {
    Stretch& t = g_stretch;
    if (p.mapped) return true;
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size = VkDeviceSize{smg::picker::kWidth} * smg::picker::kHeight * 4;
    bc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (VKF(vkCreateBuffer)(t.device, &bc, nullptr, &p.panel) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    VKF(vkGetBufferMemoryRequirements)(t.device, p.panel, &need);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size,
                            memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    void* at = nullptr;
    if (ma.memoryTypeIndex == UINT32_MAX || VKF(vkAllocateMemory)(t.device, &ma, nullptr, &p.panel_memory) != VK_SUCCESS ||
        VKF(vkBindBufferMemory)(t.device, p.panel, p.panel_memory, 0) != VK_SUCCESS ||
        VKF(vkMapMemory)(t.device, p.panel_memory, 0, VK_WHOLE_SIZE, 0, &at) != VK_SUCCESS)
        return false;
    p.mapped = static_cast<uint32_t*>(at);
    return true;
}

bool make_stretch() {
    Stretch& t = g_stretch;
    if (!t.per.empty()) return true;
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.imageType = VK_IMAGE_TYPE_2D;
    ic.format = t.format;
    ic.extent = {t.extent.width, t.extent.height, 1};
    ic.mipLevels = ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT;
    ic.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (VKF(vkCreateImage)(t.device, &ic, nullptr, &t.copy) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    VKF(vkGetImageMemoryRequirements)(t.device, t.copy, &need);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size,
                            memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    if (ma.memoryTypeIndex == UINT32_MAX || VKF(vkAllocateMemory)(t.device, &ma, nullptr, &t.memory) != VK_SUCCESS ||
        VKF(vkBindImageMemory)(t.device, t.copy, t.memory, 0) != VK_SUCCESS)
        return false;
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                               VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, t.family};
    if (VKF(vkCreateCommandPool)(t.device, &pc, nullptr, &t.pool) != VK_SUCCESS) return false;
    for (std::size_t i = 0; i < t.images.size(); i++) {
        Stretch::PerImage p{};
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, t.pool,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
        VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (VKF(vkAllocateCommandBuffers)(t.device, &ca, &p.cb) != VK_SUCCESS ||
            VKF(vkCreateFence)(t.device, &fc, nullptr, &p.done) != VK_SUCCESS ||
            VKF(vkCreateSemaphore)(t.device, &sc, nullptr, &p.ready) != VK_SUCCESS)
            return false;
        t.per.push_back(p);
    }
    return true;
}

void barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VKF(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                              nullptr, 1, &b);
}

void blit(VkCommandBuffer cb, VkImage from, VkOffset3D a, VkOffset3D b, VkImage to, VkOffset3D c, VkOffset3D d) {
    VkImageBlit r{};
    r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.srcOffsets[0] = a;
    r.srcOffsets[1] = b;
    r.dstOffsets[0] = c;
    r.dstOffsets[1] = d;
    VKF(vkCmdBlitImage)(cb, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r,
                        VK_FILTER_LINEAR);
}

// The layout the game presents its images in (the console allows it). compose() takes an image in it and hands it back in it,
// so that neither the presentation nor the game's next use of the image sees a difference.
constexpr VkImageLayout kGameLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

// Before an image is shown: stretches the cropped part over it and puts an open list (picker.h) on top. Makes `info`
// wait for that instead of for the game's semaphores; leaves `info` alone when there is nothing to do.
void compose(VkQueue queue, VkPresentInfoKHR& info) {
    Stretch& t = g_stretch;
    const int32_t x = g_crop[0], y = g_crop[1], w = g_crop[2], h = g_crop[3];
    const auto width = static_cast<int32_t>(t.extent.width), height = static_cast<int32_t>(t.extent.height);
    const bool crop = x >= 0 && y >= 0 && w > 0 && h > 0 && x + w <= width && y + h <= height && (w != width || h != height);
    const bool list = smg::picker::picture(t.panel, t.panel_version) && t.extent.width >= smg::picker::kWidth &&
                      t.extent.height >= smg::picker::kHeight;
    if (info.swapchainCount != 1 || (!crop && !list)) return;
    const uint32_t index = info.pImageIndices[0];
    if (index >= t.images.size()) return;
    if (!make_stretch()) {
        static std::atomic<bool> once{false};
        if (!once.exchange(true)) VLOG("cannot draw over the game's picture");
        drop_stretch();
        return;
    }
    Stretch::PerImage& p = t.per[index];
    VKF(vkWaitForFences)(t.device, 1, &p.done, VK_TRUE, UINT64_MAX);
    const bool panel = list && make_panel(p);
    if (panel && p.version != t.panel_version) {
        std::memcpy(p.mapped, t.panel.data(), t.panel.size() * 4);
        if (t.format == VK_FORMAT_B8G8R8A8_UNORM || t.format == VK_FORMAT_B8G8R8A8_SRGB)
            for (std::size_t i = 0; i < t.panel.size(); i++) {
                const uint32_t c = p.mapped[i];
                p.mapped[i] = (c & 0xFF00FF00u) | ((c & 0xFFu) << 16) | ((c >> 16) & 0xFFu);
            }
        p.version = t.panel_version;
    }
    VKF(vkResetFences)(t.device, 1, &p.done);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    VKF(vkBeginCommandBuffer)(p.cb, &bi);
    const VkImage image = t.images[index];
    VkImageLayout layout = kGameLayout;
    if (crop) {
        barrier(p.cb, image, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier(p.cb, t.copy, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        blit(p.cb, image, {x, y, 0}, {x + w, y + h, 1}, t.copy, {0, 0, 0}, {w, h, 1});
        barrier(p.cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        barrier(p.cb, t.copy, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        blit(p.cb, t.copy, {0, 0, 0}, {w, h, 1}, image, {0, 0, 0}, {width, height, 1});
        layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    }
    if (panel) {
        // also between two writes of the same layout: the list goes on top of the stretched picture
        barrier(p.cb, image, layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {static_cast<int32_t>(width - smg::picker::kWidth) / 2,
                              static_cast<int32_t>(height - smg::picker::kHeight) / 2, 0};
        region.imageExtent = {smg::picker::kWidth, smg::picker::kHeight, 1};
        VKF(vkCmdCopyBufferToImage)(p.cb, p.panel, image, layout, 1, &region);
    }
    barrier(p.cb, image, layout, kGameLayout);
    VKF(vkEndCommandBuffer)(p.cb);
    const std::vector<VkPipelineStageFlags> stages(info.waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    s.waitSemaphoreCount = info.waitSemaphoreCount;
    s.pWaitSemaphores = info.pWaitSemaphores;
    s.pWaitDstStageMask = stages.data();
    s.commandBufferCount = 1;
    s.pCommandBuffers = &p.cb;
    s.signalSemaphoreCount = 1;
    s.pSignalSemaphores = &p.ready;
    if (const VkResult r = VKF(vkQueueSubmit)(queue, 1, &s, p.done); r != VK_SUCCESS) {
        VLOG("compose submit -> %d", r);
        return;
    }
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &p.ready;
}

// which GPU the game renders on: the film decoder picks its backends by it and stays on that GPU
void note_render_gpu(VkPhysicalDevice pd) {
    VkPhysicalDeviceProperties props{};
    host<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(pd, &props);
    auto enumerate = host<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices");
    uint32_t n = 0;
    enumerate(g_instance.load(), &n, nullptr);
    std::vector<VkPhysicalDevice> all(n);
    enumerate(g_instance.load(), &n, all.data());
    const auto at = std::find(all.begin(), all.end(), pd);
    nxrt::gfx::note_render_gpu_info(at == all.end() ? -1 : static_cast<int>(at - all.begin()), props.vendorID, props.deviceName);
    nxrt::gfx::prewarm_hwdec_async();   // the decode device now, not at the first film
}

void create_device(Ctx* c) {
    const VkPhysicalDevice pd = arg_ptr<VkPhysicalDevice_T>(c, 0);
    VkDeviceCreateInfo ci = *arg_ptr<const VkDeviceCreateInfo>(c, 1);
    auto enumerate = host<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
    uint32_t n = 0;
    enumerate(pd, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> have(n);
    enumerate(pd, nullptr, &n, have.data());
    std::vector<const char*> ext;
    for (uint32_t i = 0; i < ci.enabledExtensionCount; i++) {
        const char* e = ci.ppEnabledExtensionNames[i];
        const bool ok = std::any_of(have.begin(), have.end(), [e](const auto& h) { return !std::strcmp(h.extensionName, e); });
        VLOG("device extension %s%s", e, ok ? "" : "  (MISSING on the host, dropped)");
        if (ok) ext.push_back(e);
    }
    ci.enabledExtensionCount = static_cast<uint32_t>(ext.size());
    ci.ppEnabledExtensionNames = ext.data();
    const VkResult r = host<PFN_vkCreateDevice>("vkCreateDevice")(pd, &ci, nullptr, arg_ptr<VkDevice>(c, 3));
    VLOG("vkCreateDevice -> %d", r);
    if (r == VK_SUCCESS) {
        note_render_gpu(pd);
        g_stretch.device = *arg_ptr<VkDevice>(c, 3);
        g_stretch.physical = pd;
        g_stretch.family = ci.pQueueCreateInfos[0].queueFamilyIndex;
    }
    ret(c, r);
}

void create_vi_surface(Ctx* c) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    const bool ok = SDL_Vulkan_CreateSurface(g_window, arg_ptr<VkInstance_T>(c, 0), nullptr, &s);
    VLOG("surface for the window: %s", ok ? "created" : SDL_GetError());
    *arg_ptr<VkSurfaceKHR>(c, 3) = s;
    ret(c, ok ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED);
}

// the shipped cache data belongs to the console's driver
void create_pipeline_cache(Ctx* c) {
    VkPipelineCacheCreateInfo ci = *arg_ptr<const VkPipelineCacheCreateInfo>(c, 1);
    ci.initialDataSize = 0;
    ci.pInitialData = nullptr;
    ret(c, host<PFN_vkCreatePipelineCache>("vkCreatePipelineCache")(arg_ptr<VkDevice_T>(c, 0), &ci, nullptr,
                                                                    arg_ptr<VkPipelineCache>(c, 3)));
}

std::atomic<uint64_t> g_frames{0};
void queue_present(Ctx* c) {
    const VkQueue queue = arg_ptr<VkQueue_T>(c, 0);
    VkPresentInfoKHR info = *arg_ptr<const VkPresentInfoKHR>(c, 1);
    compose(queue, info);
    const VkResult r = VKF(vkQueuePresentKHR)(queue, &info);
    const uint64_t n = ++g_frames;
    if (n == 1 || n % 120 == 0 || r < 0) VLOG("present %llu -> %d", static_cast<unsigned long long>(n), r);
    ret(c, r);
}

// The game validates its swapchain request against these itself, and was written for the console's answers: it wants a
// finite maxImageCount and may ask for a composite mode the desktop surface lacks (put right in create_swapchain).
std::atomic<uint32_t> g_alpha{VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
void surface_capabilities(Ctx* c) {
    auto* out = arg_ptr<VkSurfaceCapabilitiesKHR>(c, 2);
    const VkResult r = host<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>("vkGetPhysicalDeviceSurfaceCapabilitiesKHR")(
        arg_ptr<VkPhysicalDevice_T>(c, 0), reinterpret_cast<VkSurfaceKHR>(c->x[1]), out);
    if (r == VK_SUCCESS) {
        static std::atomic<bool> once{false};
        if (!once.exchange(true))
            VLOG("surface: images %u..%u, extent %ux%u, transforms 0x%x, alpha 0x%x, usage 0x%x", out->minImageCount,
                 out->maxImageCount, out->currentExtent.width, out->currentExtent.height, out->supportedTransforms,
                 out->supportedCompositeAlpha, out->supportedUsageFlags);
        g_alpha = out->supportedCompositeAlpha & (~out->supportedCompositeAlpha + 1);   // lowest supported bit
        if (!out->maxImageCount) out->maxImageCount = 8;
        out->supportedCompositeAlpha = 0xF;
        out->supportedTransforms |= VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR;   // what the console's surface offers and the game asks for
    }
    ret(c, r);
}

void create_swapchain(Ctx* c) {
    VkSwapchainCreateInfoKHR ci = *arg_ptr<const VkSwapchainCreateInfoKHR>(c, 1);
    VLOG("swapchain: %ux%u format %d, %u images, present mode %d, alpha 0x%x, usage 0x%x", ci.imageExtent.width,
         ci.imageExtent.height, ci.imageFormat, ci.minImageCount, ci.presentMode, ci.compositeAlpha, ci.imageUsage);
    ci.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(g_alpha.load());
    ci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;   // the console presents on vsync
    ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;   // for compose()
    drop_stretch();
    const VkResult r = host<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR")(arg_ptr<VkDevice_T>(c, 0), &ci, nullptr,
                                                                             arg_ptr<VkSwapchainKHR>(c, 3));
    VLOG("vkCreateSwapchainKHR -> %d", r);
    if (r == VK_SUCCESS) {
        g_stretch.extent = ci.imageExtent;
        g_stretch.format = ci.imageFormat;
        auto images = VKF(vkGetSwapchainImagesKHR);
        uint32_t n = 0;
        images(g_stretch.device, *arg_ptr<VkSwapchainKHR>(c, 3), &n, nullptr);
        g_stretch.images.resize(n);
        images(g_stretch.device, *arg_ptr<VkSwapchainKHR>(c, 3), &n, g_stretch.images.data());
    }
    ret(c, r);
}

void swapchain_images(Ctx* c) {
    uint32_t* n = arg_ptr<uint32_t>(c, 2);
    VkImage* out = arg_ptr<VkImage>(c, 3);
    const VkResult r = host<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR")(
        arg_ptr<VkDevice_T>(c, 0), reinterpret_cast<VkSwapchainKHR>(c->x[1]), n, out);
    VLOG("swapchain images: %u%s -> %d", *n, out ? "" : " (count query)", r);
    ret(c, r);
}

// Crash protection: null command buffers have been seen in submitted batches (after the device was lost) and the desktop
// driver dereferences them. Null handles are left out, the batch's semaphores stay.
void queue_submit(Ctx* c) {
    const uint32_t count = static_cast<uint32_t>(c->x[1]);
    std::vector<VkSubmitInfo> si(arg_ptr<const VkSubmitInfo>(c, 2), arg_ptr<const VkSubmitInfo>(c, 2) + count);
    std::vector<std::vector<VkCommandBuffer>> cbs(count);
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t k = 0; k < si[i].commandBufferCount; k++)
            if (si[i].pCommandBuffers[k]) cbs[i].push_back(si[i].pCommandBuffers[k]);
        if (cbs[i].size() != si[i].commandBufferCount) {
            static std::atomic<int> n{0};
            if (n.fetch_add(1) < 5)
                VLOG("submit %u of %u: %u null command buffer(s) dropped, %u wait, %u signal semaphores", i, count,
                     static_cast<unsigned>(si[i].commandBufferCount - cbs[i].size()), si[i].waitSemaphoreCount, si[i].signalSemaphoreCount);
        }
        si[i].commandBufferCount = static_cast<uint32_t>(cbs[i].size());
        si[i].pCommandBuffers = cbs[i].data();
    }
    const VkResult r = host<PFN_vkQueueSubmit>("vkQueueSubmit")(arg_ptr<VkQueue_T>(c, 0), count, si.data(),
                                                               reinterpret_cast<VkFence>(c->x[3]));
    if (r < 0) VLOG("vkQueueSubmit -> %d", r);
    ret(c, r);
}

struct Manual { const char* name; void (*fn)(Ctx*); };
const Manual kManual[] = {
    {"vkGetInstanceProcAddr", get_proc_addr},
    {"vkGetDeviceProcAddr", get_proc_addr},
    {"vkEnumerateInstanceExtensionProperties", enumerate_instance_extensions},
    {"vkCreateInstance", create_instance},
    {"vkCreateDevice", create_device},
    {"vkCreateViSurfaceNN", create_vi_surface},
    {"vkCreatePipelineCache", create_pipeline_cache},
    {"vkQueuePresentKHR", queue_present},
    {"vkQueueSubmit", queue_submit},
    {"vkGetPhysicalDeviceSurfaceCapabilitiesKHR", surface_capabilities},
    {"vkCreateSwapchainKHR", create_swapchain},
    {"vkGetSwapchainImagesKHR", swapchain_images},
};

// -- render pass bookkeeping ----------------------------------------------------------------------------------------
std::mutex g_pass_mu;
std::map<uint64_t, VkExtent2D> g_framebuffers;   // framebuffer -> size
std::map<uint64_t, VkExtent2D> g_in_pass;        // command buffer -> size of the framebuffer of its open pass

// The game records texture uploads (vkCmdCopyImage) and their barriers inside render passes. Vulkan forbids that; the
// console's driver copes, NVIDIA's desktop driver raises a CT violation and loses the device. They are held back and
// recorded, in their order, right after the pass ends, so a texture uploaded this way is one pass late.
// SMG_VK_NO_DEFER=1 records them in place, to reproduce the fault.
struct Deferred {
    bool barrier = false;
    // barrier
    VkPipelineStageFlags src_stage = 0, dst_stage = 0;
    VkDependencyFlags flags = 0;
    std::vector<VkMemoryBarrier> memory;
    std::vector<VkBufferMemoryBarrier> buffers;
    std::vector<VkImageMemoryBarrier> images;
    // copy
    VkImage src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE;
    VkImageLayout src_layout{}, dst_layout{};
    std::vector<VkImageCopy> regions;
};
std::map<uint64_t, std::vector<Deferred>> g_deferred;   // command buffer -> held back commands; guarded by g_pass_mu

void note(const Slot& s, Ctx* c) {
    std::lock_guard lk(g_pass_mu);
    static std::atomic<int> logged{0};
    if (s.name == "vkCmdBeginRenderPass") {
        const auto* bi = arg_ptr<const VkRenderPassBeginInfo>(c, 1);
        const VkExtent2D fb = g_framebuffers[reinterpret_cast<uint64_t>(bi->framebuffer)];
        g_in_pass[c->x[0]] = fb;
        const VkRect2D& a = bi->renderArea;
        if ((a.offset.x + a.extent.width > fb.width || a.offset.y + a.extent.height > fb.height) && logged.fetch_add(1) < 10)
            VLOG("render area %ux%u exceeds framebuffer %ux%u", a.extent.width, a.extent.height, fb.width, fb.height);
    } else if (s.name == "vkBeginCommandBuffer") {
        g_in_pass.erase(c->x[0]);
        g_deferred.erase(c->x[0]);
    } else if (s.name == "vkCmdEndRenderPass") {
        g_in_pass.erase(c->x[0]);
    } else if (s.name == "vkCmdSetScissor" && g_in_pass.count(c->x[0])) {
        const VkExtent2D fb = g_in_pass[c->x[0]];
        const auto* r = arg_ptr<const VkRect2D>(c, 3);
        if ((r->offset.x + r->extent.width > fb.width || r->offset.y + r->extent.height > fb.height) && logged.fetch_add(1) < 10)
            VLOG("scissor %ux%u at %d,%d exceeds framebuffer %ux%u", r->extent.width, r->extent.height, r->offset.x, r->offset.y,
                 fb.width, fb.height);
    }
}

template <class T> std::vector<T> copy_array(uint64_t ptr, uint64_t count) {
    const auto* p = reinterpret_cast<const T*>(static_cast<uintptr_t>(ptr));
    const auto n = static_cast<uint32_t>(count);
    return n ? std::vector<T>(p, p + n) : std::vector<T>();
}

bool defer_in_pass(const Slot& s, Ctx* c) {
    static const bool off = std::getenv("SMG_VK_NO_DEFER") != nullptr;
    const bool barrier = s.name == "vkCmdPipelineBarrier";
    if (off || (!barrier && s.name != "vkCmdCopyImage")) return false;
    std::lock_guard lk(g_pass_mu);
    if (!g_in_pass.count(c->x[0])) return false;
    Deferred d;
    d.barrier = barrier;
    if (barrier) {
        uint64_t stack[2];   // ninth and tenth argument
        std::memcpy(stack, reinterpret_cast<const void*>(static_cast<uintptr_t>(c->x[31])), sizeof(stack));
        d.src_stage = static_cast<uint32_t>(c->x[1]);
        d.dst_stage = static_cast<uint32_t>(c->x[2]);
        d.flags = static_cast<uint32_t>(c->x[3]);
        d.memory = copy_array<VkMemoryBarrier>(c->x[5], c->x[4]);
        d.buffers = copy_array<VkBufferMemoryBarrier>(c->x[7], c->x[6]);
        d.images = copy_array<VkImageMemoryBarrier>(stack[1], stack[0]);
    } else {
        d.src = reinterpret_cast<VkImage>(c->x[1]);
        d.src_layout = static_cast<VkImageLayout>(static_cast<uint32_t>(c->x[2]));
        d.dst = reinterpret_cast<VkImage>(c->x[3]);
        d.dst_layout = static_cast<VkImageLayout>(static_cast<uint32_t>(c->x[4]));
        d.regions = copy_array<VkImageCopy>(c->x[6], c->x[5]);
    }
    g_deferred[c->x[0]].push_back(std::move(d));
    return true;
}

void end_render_pass(Ctx* c) {
    const auto cb = arg_ptr<VkCommandBuffer_T>(c, 0);
    host<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass")(cb);
    std::vector<Deferred> held;
    {
        std::lock_guard lk(g_pass_mu);
        const auto it = g_deferred.find(c->x[0]);
        if (it == g_deferred.end()) return;
        held = std::move(it->second);
        g_deferred.erase(it);
    }
    static const auto barrier = host<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    static const auto copy = host<PFN_vkCmdCopyImage>("vkCmdCopyImage");
    for (const Deferred& d : held)
        if (d.barrier)
            barrier(cb, d.src_stage, d.dst_stage, d.flags, d.memory.size(), d.memory.data(), d.buffers.size(),
                    d.buffers.data(), d.images.size(), d.images.data());
        else
            copy(cb, d.src, d.src_layout, d.dst, d.dst_layout, d.regions.size(), d.regions.data());
}

void create_framebuffer(Ctx* c) {
    const auto* ci = arg_ptr<const VkFramebufferCreateInfo>(c, 1);
    auto* out = arg_ptr<VkFramebuffer>(c, 3);
    const VkResult r = host<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(arg_ptr<VkDevice_T>(c, 0), ci, nullptr, out);
    if (r == VK_SUCCESS) {
        std::lock_guard lk(g_pass_mu);
        g_framebuffers[reinterpret_cast<uint64_t>(*out)] = {ci->width, ci->height};
    }
    ret(c, r);
}

// -- everything else ----------------------------------------------------------------------------------------------
using Wide = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

void forward(Ctx* c, Slot& s) {
    if (!s.seen.exchange(true)) VLOG("first call: %s", s.name.c_str());
    void* h = s.host.load();
    if (!h) {
        h = host_proc(s.name.c_str());
        if (!h) { VLOG("FATAL: the host has no %s", s.name.c_str()); std::_Exit(3); }
        s.host = h;
    }
    uint64_t a[10];
    std::memcpy(a, c->x, 8 * sizeof(uint64_t));
    // AAPCS64 puts the ninth and tenth argument at the guest's stack pointer (only a few vkCmd* have them)
    std::memcpy(a + 8, reinterpret_cast<const void*>(static_cast<uintptr_t>(c->x[31])), 2 * sizeof(uint64_t));
    const int alloc = allocator_arg(s.name);
    if (alloc >= 0) a[alloc] = 0;
    const uint64_t r = reinterpret_cast<Wide>(h)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9]);
    c->x[0] = r;
    static const char* const kResult[] = {"vkWaitForFences", "vkGetFenceStatus", "vkAcquireNextImageKHR",
                                          "vkBeginCommandBuffer", "vkEndCommandBuffer"};
    if (static_cast<int32_t>(r) < 0 && (s.name.rfind("vkCreate", 0) == 0 || s.name.rfind("vkAllocate", 0) == 0 ||
                                        std::any_of(std::begin(kResult), std::end(kResult), [&](const char* n) { return s.name == n; }))) {
        static std::atomic<int> n{0};
        if (n.fetch_add(1) < 10) VLOG("%s -> %d", s.name.c_str(), static_cast<int32_t>(r));
    }
}

// one host function per slot: the handler has to know which name it stands for
template <std::size_t I>
void entry(Ctx* c) {
    Slot& s = g_slots[I];
    static const bool trace = std::getenv("SMG_VK_TRACE") != nullptr;
    if (trace) {
        std::fprintf(stderr, "T %zu %s %llx %llx %llx %llx\n", std::hash<std::thread::id>{}(std::this_thread::get_id()) % 1000, s.name.c_str(),
                     (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2], (unsigned long long)c->x[3]);
        if (s.name == "vkQueueSubmit") {
            const auto* si = arg_ptr<const VkSubmitInfo>(c, 2);
            for (uint32_t i = 0; i < static_cast<uint32_t>(c->x[1]); i++)
                for (uint32_t k = 0; k < si[i].commandBufferCount; k++)
                    std::fprintf(stderr, "T   submit %u cb %p\n", i, static_cast<void*>(si[i].pCommandBuffers[k]));
        }
    }
    note(s, c);
    if (defer_in_pass(s, c)) return;
    if (s.name == "vkCmdEndRenderPass") return end_render_pass(c);
    if (s.name == "vkCreateFramebuffer") return create_framebuffer(c);
    for (const Manual& m : kManual)
        if (s.name == m.name) {
            if (!s.seen.exchange(true)) VLOG("first call: %s", m.name);
            return m.fn(c);
        }
    forward(c, s);
}
template <std::size_t... I>
constexpr std::array<void (*)(Ctx*), sizeof...(I)> entries(std::index_sequence<I...>) { return {&entry<I>...}; }
const auto kEntries = entries(std::make_index_sequence<kSlots>{});

uint64_t thunk_for(const char* name) {
    std::lock_guard lk(g_slot_mu);
    for (std::size_t i = 0; i < g_used; i++)
        if (g_slots[i].name == name) return g_slots[i].thunk;
    // functions with float arguments would need the guest's vector registers
    for (const char* f : {"vkCmdSetDepthBias", "vkCmdSetLineWidth", "vkCmdSetDepthBounds"})
        if (!std::strcmp(name, f)) { VLOG("float arguments are not forwarded: %s", name); return 0; }
    if (g_used == kSlots) { VLOG("FATAL: out of slots at %s", name); std::_Exit(3); }
    Slot& s = g_slots[g_used];
    s.name = name;
    s.thunk = nxrt::hle_register(name, kEntries[g_used]);
    g_used++;
    return s.thunk;
}

// SDL's video calls belong to one thread; the guest's threads are busy, so the window gets its own
bool open_window() {
    std::mutex mu;
    std::condition_variable cv;
    int state = 0;
    std::thread([&] {
        const bool ok = SDL_Init(SDL_INIT_VIDEO) &&
                        (g_window = SDL_CreateWindow("Super Mario Galaxy", 1280, 720, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE));
        { std::lock_guard lk(mu); state = ok ? 1 : -1; }
        cv.notify_one();
        if (!ok) return;
        smg::pad::start();
        SDL_HideCursor();   // over the window the game draws its own pointer (pointer.cpp)
        for (SDL_Event e;;) {
            if (SDL_WaitEventTimeout(&e, 4) && e.type == SDL_EVENT_QUIT) std::_Exit(0);
            smg::pad::update();
        }
    }).detach();
    std::unique_lock lk(mu);
    cv.wait(lk, [&] { return state != 0; });
    return state == 1;
}

}  // namespace

bool install(const char* const* imports, std::size_t count) {
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (lib) g_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
    if (!g_gipa) { VLOG("no Vulkan loader on this machine"); return false; }
    if (!open_window()) { VLOG("window: %s", SDL_GetError()); return false; }
    constexpr const char* kSetCrop = "_ZN2nn2vi12SetLayerCropEPNS0_5LayerEiiii";
    nxrt::hle_register(kSetCrop, set_layer_crop);
    nxrt::module_override_symbol(kSetCrop);
    for (std::size_t i = 0; i < count; i++) {
        thunk_for(imports[i]);
        nxrt::module_override_symbol(imports[i]);
    }
    return true;
}

}  // namespace smg::vk
