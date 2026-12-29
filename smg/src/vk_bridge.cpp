// SPDX-License-Identifier: GPL-3.0-or-later
// Forwards the guest's Vulkan calls to the host driver. Guest pointers are host pointers and both ABIs are LP64, so
// structures and handles pass unchanged and integer arguments can be moved from the guest registers into a host call.
// Handled by hand: what differs between a Switch and a desktop (surface, extensions, pipeline cache) and what would hand
// guest code pointers to the host (allocation callbacks, debug chains).
#include "vk_bridge.h"
#include "fit.h"
#include "hud.h"
#include "pad.h"
#include "picker.h"
#include "vk_trace.h"

#include <dlfcn.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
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
// The game never gets the window's swapchain. It gets images of its own, and each present copies the finished one into the
// window. The desktop can declare a swapchain out of date at any time (full screen with F11 does); the console never does, the
// game has no way back from it, and so the bridge rebuilds its own swapchain without the game noticing.
struct Chain {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkSwapchainCreateInfoKHR info{};   // as created, for rebuilding
    VkSwapchainKHR window = VK_NULL_HANDLE;
    std::vector<VkImage> shown;        // the window's images
    std::vector<VkSemaphore> ready;    // one for each of them: copied, can be shown
    VkExtent2D window_extent{};
    bool shaped = false;               // the swapchain's size follows the window's shape
    VkExtent2D limit{};
    std::vector<VkImage> images;       // the game's images
    std::vector<VkDeviceMemory> memory;
    uint32_t next = 0;
    uint64_t handle = 0;               // what the game holds instead of a swapchain: a new number for each
    VkCommandPool pool = VK_NULL_HANDLE;
    struct Slot {
        VkCommandBuffer cb;
        VkFence done;
        VkSemaphore acquired;
        VkBuffer panel;   // the list of picker.h, when one is open
        VkDeviceMemory panel_memory;
        uint32_t* mapped;
        uint64_t version;
        VkBuffer readout;   // hud.h, while it is shown
        VkDeviceMemory readout_memory;
        uint32_t* readout_mapped;
    };
    std::vector<Slot> slots;
    std::size_t slot = 0;
    std::vector<uint32_t> panel;
    uint64_t panel_version = 0;
    std::vector<uint32_t> readout;
    std::vector<std::chrono::steady_clock::time_point> started;   // when the game took each of its images
} g_chain;
std::atomic<int32_t> g_crop[4];   // x, y, width, height; width 0: no crop
std::atomic<uint64_t> g_window_size{0};   // in pixels, width in the high half; the window's thread keeps it
std::mutex g_queue_mu;            // the bridge submits on the game's queue too

#define VKF(name) host<PFN_##name>(#name)

void set_layer_crop(Ctx* c) {   // nn::vi::SetLayerCrop(Layer*, x, y, width, height)
    for (int i = 0; i < 4; i++) g_crop[i] = static_cast<int32_t>(c->x[i + 1]);
    c->x[0] = 0;
}

uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags wanted) {
    VkPhysicalDeviceMemoryProperties mem{};
    VKF(vkGetPhysicalDeviceMemoryProperties)(g_chain.physical, &mem);
    for (uint32_t i = 0; i < mem.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & wanted) == wanted) return i;
    return UINT32_MAX;
}

// a mapped buffer to copy pixels from, made the first time it is needed
bool make_buffer(VkDeviceSize size, VkBuffer& buffer, VkDeviceMemory& memory, uint32_t*& mapped) {
    Chain& t = g_chain;
    if (mapped) return true;
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size = size;
    bc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (VKF(vkCreateBuffer)(t.device, &bc, nullptr, &buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    VKF(vkGetBufferMemoryRequirements)(t.device, buffer, &need);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size,
                            memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    void* at = nullptr;
    if (ma.memoryTypeIndex == UINT32_MAX || VKF(vkAllocateMemory)(t.device, &ma, nullptr, &memory) != VK_SUCCESS ||
        VKF(vkBindBufferMemory)(t.device, buffer, memory, 0) != VK_SUCCESS ||
        VKF(vkMapMemory)(t.device, memory, 0, VK_WHOLE_SIZE, 0, &at) != VK_SUCCESS)
        return false;
    mapped = static_cast<uint32_t*>(at);
    return true;
}

// How long after the game took an image the GPU had finished it: a fence behind each frame, waited for on a thread of its own
struct Timer {
    static constexpr int kFences = 8;
    VkDevice device = VK_NULL_HANDLE;
    VkFence fence[kFences]{};
    std::chrono::steady_clock::time_point started[kFences];
    std::mutex mutex;
    std::condition_variable work;
    std::thread thread;
    uint64_t sent = 0, done = 0;   // frames; their fences are used in turn
    bool stop = false;

    // with the queue locked, right after the frame's last submit
    void add(VkDevice d, VkQueue queue, std::chrono::steady_clock::time_point start) {
        std::unique_lock lock(mutex);
        if (!device) {
            device = d;
            stop = false;
            for (VkFence& f : fence) {
                VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                VKF(vkCreateFence)(device, &fc, nullptr, &f);
            }
            thread = std::thread([this] { run(); });
        }
        if (sent - done == kFences) return;   // the GPU is that far behind: this frame goes unmeasured
        const int i = static_cast<int>(sent % kFences);
        if (VKF(vkQueueSubmit)(queue, 0, nullptr, fence[i]) != VK_SUCCESS) return;
        started[i] = start;
        sent++;
        work.notify_one();
    }

    void run() {
        std::unique_lock lock(mutex);
        for (;;) {
            work.wait(lock, [this] { return stop || sent != done; });
            if (sent == done) return;
            const int i = static_cast<int>(done % kFences);
            lock.unlock();
            const VkResult r = VKF(vkWaitForFences)(device, 1, &fence[i], VK_TRUE, 1'000'000'000);
            if (r == VK_SUCCESS)
                smg::hud::latency(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started[i]).count());
            lock.lock();
            if (r == VK_SUCCESS) VKF(vkResetFences)(device, 1, &fence[i]);
            else if (r != VK_TIMEOUT) return;   // the device is lost
            else if (stop) return;
            else continue;
            done++;
        }
    }

    void close() {
        if (!device) return;
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        work.notify_one();
        thread.join();
        for (VkFence f : fence) VKF(vkDestroyFence)(device, f, nullptr);
        device = VK_NULL_HANDLE;
        sent = done = 0;
    }
};
Timer& timer() {   // never destroyed: the game ends without unwinding
    static Timer* t = new Timer;
    return *t;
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

// The layout the game presents its images in (the console allows it). The copy to the window takes an image in it and hands
// it back in it.
constexpr VkImageLayout kGameLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

void begin(VkCommandBuffer cb) {
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    VKF(vkBeginCommandBuffer)(cb, &bi);
}

// The size for the window's swapchain where the surface has none of its own (Wayland): the desktop scales whatever it gets to
// the window, so it gets the window's shape, just large enough to hold the game's picture unscaled. The rest stays black.
VkExtent2D window_shape(VkExtent2D limit) {
    const VkExtent2D game = g_chain.info.imageExtent;
    const uint64_t size = g_window_size;
    const uint64_t w = size >> 32, h = size & 0xFFFFFFFFu;
    if (!w || !h) return game;
    VkExtent2D e = game;
    if (w * game.height > h * game.width) e.width = static_cast<uint32_t>((game.height * w + h / 2) / h);
    else e.height = static_cast<uint32_t>((game.width * h + w / 2) / w);
    if (e.width <= game.width + 2) e.width = game.width;
    if (e.height <= game.height + 2) e.height = game.height;
    return {std::min(e.width, limit.width), std::min(e.height, limit.height)};
}

// (Re)builds the window's swapchain: the surface's own size, or the one window_shape() picks.
VkResult make_window_swapchain() {
    Chain& t = g_chain;
    VkSwapchainCreateInfoKHR ci = t.info;
    VkSurfaceCapabilitiesKHR caps{};
    if (const VkResult r = VKF(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(t.physical, ci.surface, &caps); r != VK_SUCCESS) return r;
    t.shaped = caps.currentExtent.width == UINT32_MAX;
    t.limit = caps.maxImageExtent;
    ci.imageExtent = t.shaped ? window_shape(t.limit) : caps.currentExtent;
    if (!ci.imageExtent.width || !ci.imageExtent.height) return VK_NOT_READY;   // minimised
    ci.oldSwapchain = t.window;
    VkSwapchainKHR made = VK_NULL_HANDLE;
    const VkResult r = VKF(vkCreateSwapchainKHR)(t.device, &ci, nullptr, &made);
    if (t.window) VKF(vkDestroySwapchainKHR)(t.device, t.window, nullptr);   // retired even when the new one failed
    t.window = made;
    t.shown.clear();
    if (r != VK_SUCCESS) return r;
    t.window_extent = ci.imageExtent;
    uint32_t n = 0;
    VKF(vkGetSwapchainImagesKHR)(t.device, t.window, &n, nullptr);
    t.shown.resize(n);
    VKF(vkGetSwapchainImagesKHR)(t.device, t.window, &n, t.shown.data());
    while (t.ready.size() < n) {
        VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore s = VK_NULL_HANDLE;
        if (const VkResult e = VKF(vkCreateSemaphore)(t.device, &sc, nullptr, &s); e != VK_SUCCESS) return e;
        t.ready.push_back(s);
    }
    return VK_SUCCESS;
}

void rebuild_window_swapchain() {
    VKF(vkDeviceWaitIdle)(g_chain.device);
    const VkResult r = make_window_swapchain();
    static std::atomic<int> n{0};
    if (n.fetch_add(1) < 20) VLOG("window swapchain rebuilt: %ux%u -> %d", g_chain.window_extent.width, g_chain.window_extent.height, r);
}

void drop_chain() {
    Chain& t = g_chain;
    if (!t.device) return;
    if (t.pool) VKF(vkDeviceWaitIdle)(t.device);
    timer().close();
    for (const auto& s : t.slots) {
        if (s.readout) VKF(vkDestroyBuffer)(t.device, s.readout, nullptr);
        if (s.readout_memory) VKF(vkFreeMemory)(t.device, s.readout_memory, nullptr);
        VKF(vkDestroyFence)(t.device, s.done, nullptr);
        VKF(vkDestroySemaphore)(t.device, s.acquired, nullptr);
        if (s.panel) VKF(vkDestroyBuffer)(t.device, s.panel, nullptr);
        if (s.panel_memory) VKF(vkFreeMemory)(t.device, s.panel_memory, nullptr);
    }
    t.slots.clear();
    if (t.pool) VKF(vkDestroyCommandPool)(t.device, t.pool, nullptr);
    if (t.window) VKF(vkDestroySwapchainKHR)(t.device, t.window, nullptr);
    for (VkSemaphore s : t.ready) VKF(vkDestroySemaphore)(t.device, s, nullptr);
    for (VkImage i : t.images) VKF(vkDestroyImage)(t.device, i, nullptr);
    for (VkDeviceMemory m : t.memory) VKF(vkFreeMemory)(t.device, m, nullptr);
    t.pool = VK_NULL_HANDLE;
    t.window = VK_NULL_HANDLE;
    t.shown.clear();
    t.ready.clear();
    t.images.clear();
    t.memory.clear();
    t.next = 0;
    t.slot = 0;
}

// the game's images, in the layout it expects them in, and what it takes to copy them to the window
VkResult make_chain_objects(uint32_t count) {
    Chain& t = g_chain;
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.imageType = VK_IMAGE_TYPE_2D;
    ic.format = t.info.imageFormat;
    ic.extent = {t.info.imageExtent.width, t.info.imageExtent.height, 1};
    ic.mipLevels = ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT;
    ic.usage = t.info.imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    for (uint32_t i = 0; i < count; i++) {
        VkImage image = VK_NULL_HANDLE;
        if (const VkResult r = VKF(vkCreateImage)(t.device, &ic, nullptr, &image); r != VK_SUCCESS) return r;
        t.images.push_back(image);
        VkMemoryRequirements need{};
        VKF(vkGetImageMemoryRequirements)(t.device, image, &need);
        VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size,
                                memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (ma.memoryTypeIndex == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (const VkResult r = VKF(vkAllocateMemory)(t.device, &ma, nullptr, &memory); r != VK_SUCCESS) return r;
        t.memory.push_back(memory);
        if (const VkResult r = VKF(vkBindImageMemory)(t.device, image, memory, 0); r != VK_SUCCESS) return r;
    }
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                               VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, t.family};
    if (const VkResult r = VKF(vkCreateCommandPool)(t.device, &pc, nullptr, &t.pool); r != VK_SUCCESS) return r;
    for (uint32_t i = 0; i < count; i++) {
        Chain::Slot s{};
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, t.pool,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
        VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (VKF(vkAllocateCommandBuffers)(t.device, &ca, &s.cb) != VK_SUCCESS ||
            VKF(vkCreateFence)(t.device, &fc, nullptr, &s.done) != VK_SUCCESS ||
            VKF(vkCreateSemaphore)(t.device, &sc, nullptr, &s.acquired) != VK_SUCCESS)
            return VK_ERROR_INITIALIZATION_FAILED;
        t.slots.push_back(s);
    }
    VkQueue queue = VK_NULL_HANDLE;
    VKF(vkGetDeviceQueue)(t.device, t.family, 0, &queue);
    begin(t.slots[0].cb);
    for (VkImage i : t.images) barrier(t.slots[0].cb, i, VK_IMAGE_LAYOUT_UNDEFINED, kGameLayout);
    VKF(vkEndCommandBuffer)(t.slots[0].cb);
    VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    s.commandBufferCount = 1;
    s.pCommandBuffers = &t.slots[0].cb;
    std::lock_guard lk(g_queue_mu);
    if (const VkResult r = VKF(vkQueueSubmit)(queue, 1, &s, VK_NULL_HANDLE); r != VK_SUCCESS) return r;
    return VKF(vkQueueWaitIdle)(queue);
}

// Copies one of the game's images into a window image: stretches the cropped part over it and puts an open list (picker.h)
// on top.
void record_copy(Chain::Slot& p, VkImage from, VkImage to) {
    Chain& t = g_chain;
    const auto width = static_cast<int32_t>(t.info.imageExtent.width), height = static_cast<int32_t>(t.info.imageExtent.height);
    const auto out_width = static_cast<int32_t>(t.window_extent.width), out_height = static_cast<int32_t>(t.window_extent.height);
    int32_t x = g_crop[0], y = g_crop[1], w = g_crop[2], h = g_crop[3];
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > width || y + h > height) x = 0, y = 0, w = width, h = height;
    const bool list = smg::picker::picture(t.panel, t.panel_version) && t.window_extent.width >= smg::picker::kWidth &&
                      t.window_extent.height >= smg::picker::kHeight &&
                      make_buffer(VkDeviceSize{smg::picker::kWidth} * smg::picker::kHeight * 4, p.panel, p.panel_memory, p.mapped);
    if (list && p.version != t.panel_version) {
        std::memcpy(p.mapped, t.panel.data(), t.panel.size() * 4);
        if (t.info.imageFormat == VK_FORMAT_B8G8R8A8_UNORM || t.info.imageFormat == VK_FORMAT_B8G8R8A8_SRGB)
            for (std::size_t i = 0; i < t.panel.size(); i++) {
                const uint32_t c = p.mapped[i];
                p.mapped[i] = (c & 0xFF00FF00u) | ((c & 0xFFu) << 16) | ((c >> 16) & 0xFFu);
            }
        p.version = t.panel_version;
    }
    begin(p.cb);
    barrier(p.cb, from, kGameLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier(p.cb, to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const smg::Fit at = smg::fit_picture(out_width, out_height, width, height);
    if (at.w != out_width || at.h != out_height) {
        const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VKF(vkCmdClearColorImage)(p.cb, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
        barrier(p.cb, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    }
    VkImageBlit r{};
    r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.srcOffsets[0] = {x, y, 0};
    r.srcOffsets[1] = {x + w, y + h, 1};
    r.dstOffsets[0] = {at.x, at.y, 0};
    r.dstOffsets[1] = {at.x + at.w, at.y + at.h, 1};
    VKF(vkCmdBlitImage)(p.cb, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r,
                        VK_FILTER_LINEAR);
    if (list) {
        // two writes of the same image: the list goes on top of the picture
        barrier(p.cb, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {static_cast<int32_t>(out_width - smg::picker::kWidth) / 2,
                              static_cast<int32_t>(out_height - smg::picker::kHeight) / 2, 0};
        region.imageExtent = {smg::picker::kWidth, smg::picker::kHeight, 1};
        VKF(vkCmdCopyBufferToImage)(p.cb, p.panel, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    if (smg::hud::shown() && make_buffer(VkDeviceSize{smg::hud::kMaxWidth} * smg::hud::kMaxHeight * 4, p.readout, p.readout_memory,
                                         p.readout_mapped)) {
        const uint32_t scale = std::max(2u, t.window_extent.height / 360);
        uint32_t wide = 0, high = 0;
        smg::hud::picture(scale, t.readout, wide, high);
        if (wide + 2 * scale <= t.window_extent.width && high + 2 * scale <= t.window_extent.height) {
            std::memcpy(p.readout_mapped, t.readout.data(), t.readout.size() * 4);
            barrier(p.cb, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageOffset = {static_cast<int32_t>(2 * scale), static_cast<int32_t>(2 * scale), 0};
            region.imageExtent = {wide, high, 1};
            VKF(vkCmdCopyBufferToImage)(p.cb, p.readout, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        }
    }
    barrier(p.cb, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    barrier(p.cb, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kGameLayout);
    VKF(vkEndCommandBuffer)(p.cb);
}

// Puts one of the game's images on the screen. Uses up the semaphores in `waits` whether or not the window can be written.
VkResult show(VkQueue queue, VkImage image, uint32_t wait_count, const VkSemaphore* waits) {
    Chain& t = g_chain;
    Chain::Slot& p = t.slots[t.slot];
    VKF(vkWaitForFences)(t.device, 1, &p.done, VK_TRUE, UINT64_MAX);
    if (t.shaped && t.window) {   // resized, or full screen on a display of another shape
        const VkExtent2D want = window_shape(t.limit);
        if (want.width != t.window_extent.width || want.height != t.window_extent.height) rebuild_window_swapchain();
    }
    VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
    uint32_t index = 0;
    for (int attempt = 0; attempt < 3 && r == VK_ERROR_OUT_OF_DATE_KHR; attempt++) {
        if (t.window)
            r = VKF(vkAcquireNextImageKHR)(t.device, t.window, UINT64_MAX, p.acquired, VK_NULL_HANDLE, &index);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) rebuild_window_swapchain();
    }
    const bool have = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
    std::vector<VkSemaphore> wait(waits, waits + wait_count);
    if (have) {
        record_copy(p, image, t.shown[index]);
        wait.push_back(p.acquired);
    }
    const std::vector<VkPipelineStageFlags> stages(wait.size(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    s.waitSemaphoreCount = static_cast<uint32_t>(wait.size());
    s.pWaitSemaphores = wait.data();
    s.pWaitDstStageMask = stages.data();
    s.commandBufferCount = have ? 1 : 0;
    s.pCommandBuffers = &p.cb;
    s.signalSemaphoreCount = have ? 1 : 0;
    s.pSignalSemaphores = have ? &t.ready[index] : nullptr;
    VKF(vkResetFences)(t.device, 1, &p.done);
    if (const VkResult e = VKF(vkQueueSubmit)(queue, 1, &s, p.done); e != VK_SUCCESS) return e;
    t.slot = (t.slot + 1) % t.slots.size();
    if (!have) return r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_NOT_READY ? VK_SUCCESS : r;
    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &t.ready[index];
    info.swapchainCount = 1;
    info.pSwapchains = &t.window;
    info.pImageIndices = &index;
    r = VKF(vkQueuePresentKHR)(queue, &info);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) rebuild_window_swapchain();   // the next frame goes to the new one
    return r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR ? VK_SUCCESS : r;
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
        g_chain.device = *arg_ptr<VkDevice>(c, 3);
        g_chain.physical = pd;
        g_chain.family = ci.pQueueCreateInfos[0].queueFamilyIndex;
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
    const VkPresentInfoKHR& info = *arg_ptr<const VkPresentInfoKHR>(c, 1);
    VkResult r = VK_SUCCESS;
    const uint32_t index = info.swapchainCount == 1 ? info.pImageIndices[0] : UINT32_MAX;
    if (index < g_chain.images.size()) {
        std::lock_guard lk(g_queue_mu);
        r = show(queue, g_chain.images[index], info.waitSemaphoreCount, info.pWaitSemaphores);
        if (smg::hud::shown() && r == VK_SUCCESS) {
            smg::hud::frame();
            if (index < g_chain.started.size()) timer().add(g_chain.device, queue, g_chain.started[index]);
        }
    }
    if (info.pResults) info.pResults[0] = r;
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
    ci.pNext = nullptr;
    ci.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(g_alpha.load());
    ci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;   // the console presents on vsync
    ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;   // the copy of the game's image
    ci.oldSwapchain = VK_NULL_HANDLE;                   // the bridge keeps track of its own
    drop_chain();
    g_chain.info = ci;
    VkResult r = make_window_swapchain();
    if (r == VK_SUCCESS) r = make_chain_objects(static_cast<uint32_t>(g_chain.shown.size()));
    VLOG("vkCreateSwapchainKHR -> %d", r);
    if (r == VK_SUCCESS)
        *arg_ptr<uint64_t>(c, 3) = ++g_chain.handle;
    else
        drop_chain();
    ret(c, r);
}

void destroy_swapchain(Ctx* c) {
    if (c->x[1] == g_chain.handle) drop_chain();   // an earlier one was dropped when its successor was made
    c->x[0] = 0;
}

void swapchain_images(Ctx* c) {
    uint32_t* n = arg_ptr<uint32_t>(c, 2);
    VkImage* out = arg_ptr<VkImage>(c, 3);
    const auto have = static_cast<uint32_t>(g_chain.images.size());
    VkResult r = VK_SUCCESS;
    if (out) {
        if (*n < have) r = VK_INCOMPLETE;
        *n = std::min(*n, have);
        std::copy_n(g_chain.images.begin(), *n, out);
    } else {
        *n = have;
    }
    VLOG("swapchain images: %u%s -> %d", *n, out ? "" : " (count query)", r);
    ret(c, r);
}

// The game's images are used in turn; the copy in show() orders itself before the game's next write. Its semaphore and fence
// still have to be signalled.
void acquire_next_image(Ctx* c) {
    Chain& t = g_chain;
    if (t.images.empty()) return ret(c, VK_ERROR_SURFACE_LOST_KHR);
    VkSemaphore semaphore = reinterpret_cast<VkSemaphore>(c->x[3]);
    const VkFence fence = reinterpret_cast<VkFence>(c->x[4]);
    VkQueue queue = VK_NULL_HANDLE;
    VKF(vkGetDeviceQueue)(t.device, t.family, 0, &queue);
    VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    s.signalSemaphoreCount = semaphore ? 1 : 0;
    s.pSignalSemaphores = &semaphore;
    VkResult r;
    {
        std::lock_guard lk(g_queue_mu);
        r = VKF(vkQueueSubmit)(queue, 1, &s, fence);
    }
    if (r == VK_SUCCESS) {
        t.started.resize(t.images.size());
        t.started[t.next] = std::chrono::steady_clock::now();
        *arg_ptr<uint32_t>(c, 5) = t.next;
        t.next = (t.next + 1) % t.images.size();
    }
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
    VkResult r;
    {
        std::lock_guard lk(g_queue_mu);
        r = host<PFN_vkQueueSubmit>("vkQueueSubmit")(arg_ptr<VkQueue_T>(c, 0), count, si.data(), reinterpret_cast<VkFence>(c->x[3]));
    }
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
    {"vkAcquireNextImageKHR", acquire_next_image},
    {"vkDestroySwapchainKHR", destroy_swapchain},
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
    Trace& trace = Trace::get();
    if (trace.on()) {
        const auto thread = static_cast<unsigned>(std::hash<std::thread::id>{}(std::this_thread::get_id()) % 1000);
        trace.line("%03u %s %llx %llx %llx %llx", thread, s.name.c_str(), (unsigned long long)c->x[0], (unsigned long long)c->x[1],
                   (unsigned long long)c->x[2], (unsigned long long)c->x[3]);
        if (s.name == "vkQueueSubmit") {
            const auto* si = arg_ptr<const VkSubmitInfo>(c, 2);
            for (uint32_t i = 0; i < static_cast<uint32_t>(c->x[1]); i++)
                for (uint32_t k = 0; k < si[i].commandBufferCount; k++)
                    trace.line("%03u   submit %u cb %p", thread, i, static_cast<void*>(si[i].pCommandBuffers[k]));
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
            if (SDL_WaitEventTimeout(&e, 4)) {
                if (e.type == SDL_EVENT_QUIT) std::_Exit(0);
                if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_F11 && !e.key.repeat)
                    SDL_SetWindowFullscreen(g_window, !(SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN));
                if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_F3 && !e.key.repeat) smg::hud::toggle();
            }
            int width = 0, height = 0;
            if (SDL_GetWindowSizeInPixels(g_window, &width, &height))
                g_window_size = static_cast<uint64_t>(width) << 32 | static_cast<uint32_t>(height);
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
