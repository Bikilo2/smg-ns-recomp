// SPDX-License-Identifier: GPL-3.0-or-later
// Boot harness for Super Mario Galaxy: maps the ExeFS, registers the lifted modules, enters the guest at rtld as the
// console does. No game hooks. Vulkan goes to the host driver (vk_bridge.cpp).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <iterator>

#include <nxrecomp/ctx.h>

#include "autosave.h"
#include "nxrt/services.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/game.h"
#include "nxrt/hooks.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/module.h"
#include "nxrt/nxmodule.h"
#include "nxrt/runtime.h"

#include "movie.h"
#include "png.h"
#include "pointer.h"
#include "resolution.h"
#include "smg_modules.h"
#include "vk_bridge.h"

namespace {

// The Vulkan functions `main` imports (the standard API names).
const char* const kVulkan[] = {
    "vkAcquireNextImageKHR",
    "vkAllocateCommandBuffers",
    "vkAllocateDescriptorSets",
    "vkAllocateMemory",
    "vkBeginCommandBuffer",
    "vkBindBufferMemory",
    "vkBindImageMemory",
    "vkCmdBeginQuery",
    "vkCmdBeginRenderPass",
    "vkCmdBindDescriptorSets",
    "vkCmdBindIndexBuffer",
    "vkCmdBindPipeline",
    "vkCmdBindVertexBuffers",
    "vkCmdCopyImage",
    "vkCmdCopyImageToBuffer",
    "vkCmdDraw",
    "vkCmdDrawIndexed",
    "vkCmdEndQuery",
    "vkCmdEndRenderPass",
    "vkCmdPipelineBarrier",
    "vkCmdPushConstants",
    "vkCmdResetQueryPool",
    "vkCmdSetScissor",
    "vkCmdSetViewport",
    "vkCmdWriteTimestamp",
    "vkCreateBuffer",
    "vkCreateCommandPool",
    "vkCreateDescriptorPool",
    "vkCreateDescriptorSetLayout",
    "vkCreateDevice",
    "vkCreateFence",
    "vkCreateFramebuffer",
    "vkCreateGraphicsPipelines",
    "vkCreateImage",
    "vkCreateImageView",
    "vkCreateInstance",
    "vkCreatePipelineCache",
    "vkCreatePipelineLayout",
    "vkCreateQueryPool",
    "vkCreateRenderPass",
    "vkCreateSampler",
    "vkCreateSemaphore",
    "vkCreateShaderModule",
    "vkCreateSwapchainKHR",
    "vkCreateViSurfaceNN",
    "vkDestroyBuffer",
    "vkDestroyCommandPool",
    "vkDestroyDescriptorPool",
    "vkDestroyDescriptorSetLayout",
    "vkDestroyDevice",
    "vkDestroyFence",
    "vkDestroyFramebuffer",
    "vkDestroyImage",
    "vkDestroyImageView",
    "vkDestroyInstance",
    "vkDestroyPipeline",
    "vkDestroyPipelineCache",
    "vkDestroyPipelineLayout",
    "vkDestroyQueryPool",
    "vkDestroyRenderPass",
    "vkDestroySampler",
    "vkDestroySemaphore",
    "vkDestroyShaderModule",
    "vkDestroySurfaceKHR",
    "vkDestroySwapchainKHR",
    "vkEndCommandBuffer",
    "vkEnumeratePhysicalDevices",
    "vkFlushMappedMemoryRanges",
    "vkFreeCommandBuffers",
    "vkFreeDescriptorSets",
    "vkFreeMemory",
    "vkGetBufferMemoryRequirements",
    "vkGetDeviceQueue",
    "vkGetFenceStatus",
    "vkGetImageMemoryRequirements",
    "vkGetImageMemoryRequirements2",
    "vkGetImageSubresourceLayout",
    "vkGetInstanceProcAddr",
    "vkGetPhysicalDeviceFeatures",
    "vkGetPhysicalDeviceMemoryProperties",
    "vkGetPhysicalDeviceProperties",
    "vkGetPhysicalDeviceQueueFamilyProperties",
    "vkGetPhysicalDeviceSurfaceCapabilitiesKHR",
    "vkGetPhysicalDeviceSurfaceFormatsKHR",
    "vkGetPhysicalDeviceSurfacePresentModesKHR",
    "vkGetPhysicalDeviceSurfaceSupportKHR",
    "vkGetPipelineCacheData",
    "vkGetQueryPoolResults",
    "vkGetSwapchainImagesKHR",
    "vkInvalidateMappedMemoryRanges",
    "vkMapMemory",
    "vkMergePipelineCaches",
    "vkQueuePresentKHR",
    "vkQueueSubmit",
    "vkResetCommandBuffer",
    "vkResetFences",
    "vkUnmapMemory",
    "vkUpdateDescriptorSets",
    "vkWaitForFences",
};

[[noreturn]] void die(const std::string& why) {
    std::fprintf(stderr, "smg_boot: %s\n", why.c_str());
    nxrt::log_flush();
    std::_Exit(2);
}

// The pool of the resources that stay loaded, the player's model among them, is exactly 9 MB: a mod with a bigger one
// fills it and the game stops. sites/sites-main-*.txt: the call that makes the pool, its size in x0.
constexpr uint64_t kStationedPool100 = 0x710023cfb8, kStationedPool120 = 0x710023a3b4, kStationedPool131 = 0x710023c214;

void bigger_pool(Ctx* c, uint64_t, void*) {
    if (c->x[0] == 0x900000) c->x[0] = 0xD00000;   // 4 MB more
}

bool has_mods(const std::string& dir) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (std::filesystem::is_directory(it->path() / "romfs", ec)) return true;
    return false;
}

}  // namespace

extern "C" const char* smg_rt_build_stamp(void) { return SMG_BUILD_STAMP; }

extern "C" int smg_rt_main(int argc, char** argv, const SmgModule* modules, int count) {
    std::string exefs, romfs, log = "smg_boot.log";
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--exefs")) exefs = argv[i + 1];
        else if (!std::strcmp(argv[i], "--romfs")) romfs = argv[i + 1];
        else if (!std::strcmp(argv[i], "--log")) log = argv[i + 1];
        else die("usage: smg_boot --exefs DIR --romfs DIR [--log FILE]");
    }
    if (exefs.empty() || romfs.empty()) die("usage: smg_boot --exefs DIR --romfs DIR [--log FILE]");

    static nxrt::game::Info info;
    info.id = "smg";
    info.title = "Super Mario Galaxy";
    info.product = info.title;
    info.program_id = 0x010099C022B96000ull;
    // the build id of `main` tells the supported versions apart
    unsigned char id[20] = {};
    if (FILE* f = std::fopen((exefs + "/main").c_str(), "rb")) {
        if (std::fseek(f, 0x40, SEEK_SET) || std::fread(id, 1, sizeof id, f) != sizeof id) id[0] = 0;
        std::fclose(f);
    }
    char hex[2 * sizeof id + 1];
    for (std::size_t i = 0; i < sizeof id; i++) std::snprintf(hex + 2 * i, 3, "%02X", id[i]);
    // a build made from the other version of the game would crash somewhere inside it
    for (int i = 0; i < count; i++)
        if (modules[i].build && *modules[i].build && std::strcmp(modules[i].build, hex))
            die("this build was made from another version of the game: run Set up again");
    info.version = id[0] == 0x9D ? "1.3.1" : id[0] == 0x0B ? "1.2.0" : "1.0.0";
    info.save_folder = "SMGRecomp";
    // The languages in the game's romfs. Without them the runtime offers American English only, whatever the player picks.
    info.title_defaults = [](nxrt::services::TitleProfile& p) {
        using L = nxrt::services::Language;
        for (const L l : {L::Japanese, L::AmericanEnglish, L::BritishEnglish, L::French, L::CanadianFrench, L::German, L::Italian,
                          L::Spanish, L::LatinAmericanSpanish, L::Dutch, L::BrazilianPortuguese, L::Korean, L::SimplifiedChinese,
                          L::TraditionalChinese})
            p.supported_languages |= 1u << static_cast<unsigned>(l);
        // v1.3.1 mounts a cache storage at boot; a size above 0 makes the runtime create it (the sizes are our own choice)
        p.cache_save_size = 64ull << 20;
        p.cache_save_journal = 8ull << 20;
    };
    nxrt::game::set_current(&info);

    nxrt::InitOptions opt;
    opt.log_path = log.c_str();
    if (!nxrt::init(opt)) die("runtime start-up failed");
    nxrt::config_set("fs", "exefs", exefs.c_str());
    nxrt::config_set("fs", "romfs", romfs.c_str());
    nxrt::config_set("process", "program_id", "0x010099C022B96000");
    nxrt::config_set("boot", "link", "host");
    nxrt::config_set("boot", "guest_relinks", "1");
    // file mods: <mods>/<name>/romfs/... is laid over the game's files. Beside the saves, where the launcher opens it.
    const char* data = std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    const std::string mods = data && *data == '/' ? std::string(data) + "/SMGRecomp/mods"
                                                  : std::string(home ? home : ".") + "/.local/share/SMGRecomp/mods";
    nxrt::config_set("fs", "mods", mods.c_str());
    if (has_mods(mods))   // without a mod the game keeps its own sizes
        for (const uint64_t at : {kStationedPool100, kStationedPool120, kStationedPool131}) nxrt::hook_add_inline(at, bigger_pool);
    // For a crash report: the memory each register points at.
    nxrt::config_set("debug", "dump_ptrs", "96");
    // The ray surfing crash of 1.3.1: the drawing's stream pointer, one and two steps from its global, as they are then.
    if (!std::strcmp(info.version, "1.3.1")) nxrt::config_set("debug", "dump_at", "0x7100916050>1,0x7100916050>2");

    for (int i = 0; i < count; i++) {
        const SmgModule& g = modules[i];
        nxrt::LoadOptions lo;
        lo.name = g.file;
        lo.base = g.nx->base;
        lo.max_image_size = 0x100000000ull;   // main declares a 3 GB image (mostly bss); it ends below mem::kRemoteBase
        std::string err;
        nxrt::Module* m = nxrt::module_load_nso_file((exefs + "/" + g.file).c_str(), lo, &err);
        if (!m) die(std::string("cannot load ") + g.file + ": " + err);
        if (m->base() != g.nx->base) die(std::string(g.file) + " is not mapped where it was lifted for");
        const nxrt::RegResult r = nxrt::nxmodule_register(m, g.nx, *g.abi);
        if (!r.ok()) die(std::string("lifted module refused: ") + r.message);
    }
    if (!smg::vk::install(kVulkan, std::size(kVulkan))) die("Vulkan or the window is not available");
    smg::movie::install();
    smg::autosave::start();
    smg::pointer::install();
    smg::resolution::install(info.version);
    smg::png::install(info.version);
    if (!nxrt::module_link_all()) die("linking the modules failed (see the log)");

    const uint32_t h = nxrt::kernel::main_thread_adopt(1u << 20, "main");
    if (!h) die("cannot create the main thread");
    Ctx* ctx = nxrt::kernel::current_ctx();
    ctx->x[0] = ctx->x[2] = ctx->x[3] = ctx->x[30] = 0;
    ctx->x[1] = h;   // the console loader passes the main thread handle; SDK mutexes compare against it
    nxrt::dispatch_call(ctx, modules[0].nx->base);
    std::fprintf(stderr, "smg_boot: the guest returned (x0 = %llu)\n", static_cast<unsigned long long>(ctx->x[0]));
    nxrt::kernel::main_thread_release();
    nxrt::shutdown();
    return 0;
}
