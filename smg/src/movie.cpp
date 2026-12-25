// SPDX-License-Identifier: GPL-3.0-or-later
// The films (VP9, 1080p60, no audio track) on the host. The game demuxes them with its own movie::Extractor, but its
// movie::Decoder ends in the console's hardware decoder, which does not exist here (black picture). This answers the
// decoder's virtual methods: the GPU decodes through the runtime's FFmpeg (Vulkan Video, or NVDEC on NVIDIA), libvpx
// decodes on the CPU where the GPU cannot ([media] hwdec = false keeps the GPU out); subsdk0's vtable reaches them through symbolic relocations.
//
// What main's VideoPlayer does with it: four auto-clear events (input, output, format, error). While the input event is
// signalled it feeds packets and never looks at the output event, so this decoder holds one picture at most and signals
// input again only once that picture is released. It copies pictures into its own queue, which limits how far it runs
// ahead. Pictures are NV12 without padding; their offsets come from the "nv12-y-offset"/"nv12-uv-offset" keys.
#include "movie.h"

#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>

#include <nxrecomp/ctx.h>

#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/module.h"
#include "video_ffmpeg.h"   // runtime/src/media

namespace smg::movie {
namespace {

#define MLOG(...) do { std::fprintf(stderr, "movie: " __VA_ARGS__); std::fputc('\n', stderr); std::fflush(stderr); } while (0)

constexpr std::size_t kInputBytes = 8u << 20;
constexpr int kNoOutput = 0x100e, kBadArgument = 0x100b;
constexpr uint32_t kEndOfStream = 4;

struct Decoder {
    nxrt::media::FfDec* hw = nullptr;   // the GPU's decoder; null: libvpx
    vpx_codec_ctx_t vpx{};
    bool open = false, pending = false;
    std::vector<uint8_t> input = std::vector<uint8_t>(kInputBytes);
    std::vector<uint8_t> picture;   // NV12
    int width = 0, height = 0;
    long pts = 0;
    uint64_t events = 0;   // guest movie::DecoderEvents: four nn::os::EventType*
    uint64_t pictures = 0;
    ~Decoder() {
        nxrt::media::ffdec_destroy(hw);
        if (open) vpx_codec_destroy(&vpx);
    }
};

std::mutex g_mu;
std::map<uint64_t, std::unique_ptr<Decoder>> g_decoders;   // guest movie::Decoder* -> state

Decoder& decoder(uint64_t self) {
    std::lock_guard lk(g_mu);
    auto& d = g_decoders[self];
    if (!d) d = std::make_unique<Decoder>();
    return *d;
}

template <class T> T* ptr(uint64_t a) { return reinterpret_cast<T*>(static_cast<uintptr_t>(a)); }
uint64_t addr(const void* p) { return reinterpret_cast<uintptr_t>(p); }

// calls a guest function and puts back what the dispatcher keeps in the context
void guest(Ctx* c, const char* symbol, uint64_t a0, uint64_t a1, uint64_t a2 = 0) {
    const uint64_t f = nxrt::module_find_symbol(symbol);
    if (!f) { MLOG("missing guest function %s", symbol); return; }
    const uint64_t lr = c->x[30], fn = c->fn;
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    nxrt::dispatch_call(c, f);
    c->x[30] = lr;
    c->fn = fn;
}

enum Event { kInput = 0, kOutput = 1 };
void signal(Ctx* c, const Decoder& d, Event e) {
    const uint64_t event = d.events ? ptr<uint64_t>(d.events)[e] : 0;
    if (event) guest(c, "_ZN2nn2os11SignalEventEPNS0_9EventTypeE", event, 0);
}

void take_picture(Decoder& d, const vpx_image_t& img) {
    d.width = static_cast<int>(img.d_w) & ~1;
    d.height = static_cast<int>(img.d_h) & ~1;
    const std::size_t w = d.width, h = d.height;
    d.picture.resize(w * h * 3 / 2);
    uint8_t* out = d.picture.data();
    for (std::size_t y = 0; y < h; y++, out += w) std::memcpy(out, img.planes[VPX_PLANE_Y] + y * img.stride[VPX_PLANE_Y], w);
    for (std::size_t y = 0; y < h / 2; y++, out += w) {
        const uint8_t* u = img.planes[VPX_PLANE_U] + y * img.stride[VPX_PLANE_U];
        const uint8_t* v = img.planes[VPX_PLANE_V] + y * img.stride[VPX_PLANE_V];
        for (std::size_t x = 0; x < w / 2; x++) {
            out[2 * x] = u[x];
            out[2 * x + 1] = v[x];
        }
    }
}

// false: the GPU cannot decode this stream (the caller hands the same packet to libvpx)
bool decode_hw(Decoder& d, const uint8_t* data, std::size_t size) {
    std::vector<nxrt::media::FfDecPicture> out;
    if (!nxrt::media::ffdec_decode(d.hw, data, size, d.pts, &out)) return false;
    if (!out.empty()) {
        d.width = out.back().w & ~1;
        d.height = out.back().h & ~1;
        d.picture = std::move(out.back().nv12);
        d.pending = true;
    }
    return true;
}

void decode_sw(Decoder& d, const uint8_t* data, std::size_t size) {
    if (!d.open) return;
    if (vpx_codec_decode(&d.vpx, data, static_cast<unsigned>(size), nullptr, 0) != VPX_CODEC_OK) {
        MLOG("decode error: %s", vpx_codec_error(&d.vpx));
        return;
    }
    vpx_codec_iter_t it = nullptr;
    while (const vpx_image_t* img = vpx_codec_get_frame(&d.vpx, &it)) {
        if (img->fmt != VPX_IMG_FMT_I420) { MLOG("unexpected picture format %d", img->fmt); continue; }
        take_picture(d, *img);
        d.pending = true;
    }
}

// -- movie::Decoder -------------------------------------------------------------------------------------------------
void ok(Ctx* c) { c->x[0] = 0; }

void destroy(Ctx* c) {
    std::lock_guard lk(g_mu);
    g_decoders.erase(c->x[0]);
}

void register_events(Ctx* c) {
    decoder(c->x[0]).events = c->x[1];
    MLOG("events registered");
    c->x[0] = 0;
}

void configure(Ctx* c) {
    Decoder& d = decoder(c->x[0]);
    if (d.open) vpx_codec_destroy(&d.vpx);
    vpx_codec_dec_cfg_t cfg{};
    cfg.threads = 8;
    d.open = vpx_codec_dec_init(&d.vpx, vpx_codec_vp9_dx(), &cfg, 0) == VPX_CODEC_OK;
    if (d.open) vpx_codec_control(&d.vpx, VP9D_SET_ROW_MT, 1);
    d.pending = false;
    d.pictures = 0;
    nxrt::media::ffdec_destroy(d.hw);
    d.hw = nullptr;
    std::string why = "[media] hwdec = false";
    if (nxrt::config_get_bool("media", "hwdec", true)) d.hw = nxrt::media::ffdec_create(9, &why);
    if (d.hw) MLOG("VP9 on the GPU (%s)", nxrt::media::ffdec_hw_name());
    else if (d.open) MLOG("VP9 on the CPU (libvpx): %s", why.c_str());
    else MLOG("no VP9 decoder");
    c->x[0] = d.hw || d.open ? 0 : 0x1000;
}

void start(Ctx* c) {
    signal(c, decoder(c->x[0]), kInput);
    c->x[0] = 0;
}

void stop(Ctx* c) {
    Decoder& d = decoder(c->x[0]);
    d.pending = false;
    MLOG("stopped after %llu pictures", static_cast<unsigned long long>(d.pictures));
    c->x[0] = 0;
}

void flush(Ctx* c) {
    Decoder& d = decoder(c->x[0]);
    d.pending = false;
    nxrt::media::ffdec_flush(d.hw);
    c->x[0] = 0;
}

void acquire_input(Ctx* c) {   // (int* index, int* more)
    *ptr<int>(c->x[1]) = 0;
    *ptr<int>(c->x[2]) = 0;
    c->x[0] = 0;
}

void input_buffer(Ctx* c) {   // (int index, Buffer*)
    Decoder& d = decoder(c->x[0]);
    const uint64_t buffer = c->x[2];
    guest(c, "_ZN5movie6Buffer18SetDataAndCapacityEPvm", buffer, addr(d.input.data()), d.input.size());
    std::memset(ptr<void>(buffer), 0, 8);   // offset and size
    c->x[0] = 0;
}

void send_input(Ctx* c) {   // (int index, int offset, int size, long pts, unsigned flags)
    Decoder& d = decoder(c->x[0]);
    const uint64_t offset = static_cast<uint32_t>(c->x[2]), size = static_cast<uint32_t>(c->x[3]);
    const auto flags = static_cast<uint32_t>(c->x[5]);
    d.pts = static_cast<long>(c->x[4]);
    if (size && offset + size <= d.input.size()) {
        const uint8_t* data = d.input.data() + offset;
        if (d.hw && !decode_hw(d, data, size)) {
            MLOG("the GPU decoder failed after %llu pictures, libvpx goes on", static_cast<unsigned long long>(d.pictures));
            nxrt::media::ffdec_destroy(d.hw);
            d.hw = nullptr;
        }
        if (!d.hw) decode_sw(d, data, size);
    }
    if (d.pending) signal(c, d, kOutput);
    else if (!(flags & kEndOfStream)) signal(c, d, kInput);
    c->x[0] = 0;
}

void acquire_output(Ctx* c) {   // (int* index, long* pts, unsigned* flags, int* more)
    Decoder& d = decoder(c->x[0]);
    *ptr<int>(c->x[4]) = 0;
    if (!d.pending) { c->x[0] = kNoOutput; return; }
    *ptr<int>(c->x[1]) = 0;
    *ptr<long>(c->x[2]) = d.pts;
    *ptr<uint32_t>(c->x[3]) = 0;
    c->x[0] = 0;
}

void output_size(Ctx* c) {   // (int* bytes, int* alignment)
    Decoder& d = decoder(c->x[0]);
    *ptr<int>(c->x[1]) = static_cast<int>(d.picture.size());
    *ptr<int>(c->x[2]) = 1;
    c->x[0] = 0;
}

void set_offsets(Ctx* c, const Decoder& d, uint64_t media_data) {
    guest(c, "_ZN5movie9MediaData8SetInt32EPKci", media_data, addr("nv12-y-offset"), 0);
    guest(c, "_ZN5movie9MediaData8SetInt32EPKci", media_data, addr("nv12-uv-offset"),
          static_cast<uint64_t>(d.width) * d.height);
}

void output_format(Ctx* c) {   // (int index, MediaData*)
    set_offsets(c, decoder(c->x[0]), c->x[2]);
    c->x[0] = 0;
}

void output_buffer(Ctx* c) {   // (int index, Buffer*[, MediaData*])
    Decoder& d = decoder(c->x[0]);
    const uint64_t buffer = c->x[2];
    uint8_t* data = *ptr<uint8_t*>(buffer + 0x28);
    const uint64_t capacity = *ptr<uint64_t>(buffer + 0x18);
    if (!d.pending || !data || capacity < d.picture.size()) { c->x[0] = kBadArgument; return; }
    std::memcpy(data, d.picture.data(), d.picture.size());
    ptr<int>(buffer)[0] = 0;
    ptr<int>(buffer)[1] = static_cast<int>(d.picture.size());
    c->x[0] = 0;
}

void release_output(Ctx* c) {
    Decoder& d = decoder(c->x[0]);
    if (d.pending) {
        d.pending = false;
        d.pictures++;
        signal(c, d, kInput);
    }
    c->x[0] = 0;
}

// movie::Decoder's virtual methods in the order of its vtable. The game's own dynamic linker fills the real one, so the
// runtime's symbol overrides never reach it: the object made here gets a table of host thunks instead.
struct Method { const char* name; void (*fn)(Ctx*); };
const Method kMethods[] = {
    {"~Decoder", destroy},
    {"~Decoder deleting", destroy},   // never called: the player frees the object itself
    {"Configure", configure},
    {"RegisterClientEvents", register_events},
    {"GetOutputFormat", ok},          // only asked for after a format event, which is never signalled
    {"Start", start},
    {"Stop", stop},
    {"Reset", flush},
    {"Flush", flush},
    {"AcquireInputBufferIndex", acquire_input},
    {"GetInputBuffer", input_buffer},
    {"SendInputBufferForDecode", send_input},
    {"AcquireOutputBufferIndex", acquire_output},
    {"GetOutputBuffer", output_buffer},
    {"GetOutputBufferSize", output_size},
    {"ReleaseOutputBufferIndex", release_output},
    {"GetLastError", ok},
    {"GetOutputBuffer with format", output_buffer},
    {"GetOutputBufferFormat", output_format},
};
uint64_t g_vtable[std::size(kMethods)];

// The game's constructor would set up the hardware codec, so the object is just its vtable pointer.
void construct(Ctx* c) {   // (this, DecoderType, DecoderOutputFormat, DecoderMode, int)
    ptr<uint64_t>(c->x[0])[0] = addr(g_vtable);
    ptr<uint64_t>(c->x[0])[1] = 0;
    std::lock_guard lk(g_mu);
    g_decoders.erase(c->x[0]);
    MLOG("decoder on the host");
}

}  // namespace

void install() {
    for (std::size_t i = 0; i < std::size(kMethods); i++)
        g_vtable[i] = nxrt::hle_register((std::string("smg::movie ") + kMethods[i].name).c_str(), kMethods[i].fn);
    // the constructor is called directly, so overriding its symbol works
    constexpr const char* kConstructor = "_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi";
    nxrt::hle_register(kConstructor, construct);
    nxrt::module_override_symbol(kConstructor);
}

}  // namespace smg::movie
