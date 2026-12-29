// SPDX-License-Identifier: GPL-3.0-or-later
#include "png_ahead.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "png_decode.h"

namespace smg::png {
namespace {

// A job keeps up to 16 pictures, 0x150 bytes apart. Each says where its file is: its length at 8, then up to eight
// pieces of 0x28 bytes {pointer to the piece's buffer, offset in it, -, first byte of the file in it, end}.
constexpr uint64_t kPictures = 16, kPictureSize = 0x150, kPieces = 8;
constexpr uint64_t kLargestFile = 64 << 20;
constexpr size_t kMostAhead = 256 << 20;  // of decoded pictures waiting for their turn

// Puts the file together, as the game does before it hands it to libpng.
bool gather(uint64_t picture, std::vector<uint8_t>& file) {
    const uint64_t size = rd64(picture + 8);
    if (size < 33 || size > kLargestFile) return false;
    file.resize(size);
    uint64_t at = 0;
    for (uint64_t i = 0; i < kPieces && at < size; i++) {
        const uint64_t piece = picture + 0x10 + i * 0x28;
        const uint64_t buffer = rd64(piece), offset = rd64(piece + 8), first = rd64(piece + 0x18), end = rd64(piece + 0x20);
        if (end <= at) continue;
        if (!buffer || first > at || !rd64(buffer)) return false;
        const uint64_t bytes = std::min(end, size) - at;
        std::memcpy(file.data() + at, reinterpret_cast<const void*>(rd64(buffer) + offset + (at - first)), bytes);
        at += bytes;
    }
    return at == size;
}

struct Picture {
    std::vector<uint8_t> file, pixels;
    Header info{};
    size_t room = 0;  // what the decoded picture takes
    uint64_t number = 0;
    enum { Waiting, Running, Done } state = Waiting;
    bool good = false;

    void decode_now() { good = decode(file.data(), file.size(), info, pixels); }
};

struct Ahead {
    std::mutex mutex;
    std::condition_variable work, done;
    std::deque<std::shared_ptr<Picture>> queue;
    std::map<uint64_t, std::shared_ptr<Picture>> pictures;  // by where the game describes them
    size_t room = 0;
    uint64_t number = 0;
    unsigned threads = 0;

    Ahead() {
        const unsigned cores = std::thread::hardware_concurrency();
        threads = cores >= 4 ? std::min(cores - 2, 4u) : 0;  // the game keeps two cores busy
        for (unsigned i = 0; i < threads; i++) std::thread([this] { run(); }).detach();
    }

    void run() {
        std::unique_lock lock(mutex);
        for (;;) {
            work.wait(lock, [this] { return !queue.empty(); });
            const std::shared_ptr<Picture> picture = queue.front();
            queue.pop_front();
            if (picture->state != Picture::Waiting) continue;
            picture->state = Picture::Running;
            lock.unlock();
            picture->decode_now();
            lock.lock();
            picture->state = Picture::Done;
            done.notify_all();
        }
    }

    void drop(std::map<uint64_t, std::shared_ptr<Picture>>::iterator it) {
        if (it->second->state == Picture::Waiting) it->second->state = Picture::Done;  // nobody is to decode it now
        room -= it->second->room;
        pictures.erase(it);
    }

    void add(uint64_t at, std::shared_ptr<Picture> picture) {
        std::lock_guard lock(mutex);
        if (auto it = pictures.find(at); it != pictures.end()) drop(it);
        // jobs the game gave up are never asked for: the oldest make room
        while (room + picture->room > kMostAhead && !pictures.empty())
            drop(std::min_element(pictures.begin(), pictures.end(),
                                  [](const auto& a, const auto& b) { return a.second->number < b.second->number; }));
        picture->number = number++;
        room += picture->room;
        pictures[at] = picture;
        queue.push_back(std::move(picture));
        work.notify_one();
    }

    // The picture described at `at`, decoded, if it was read ahead and its file is still `file`
    std::shared_ptr<Picture> take(uint64_t at, const std::vector<uint8_t>& file) {
        std::unique_lock lock(mutex);
        const auto it = pictures.find(at);
        if (it == pictures.end()) return nullptr;
        std::shared_ptr<Picture> picture = it->second;
        const bool mine = picture->state == Picture::Waiting;  // no thread has come to it yet
        drop(it);
        if (picture->file != file || mine) return nullptr;
        done.wait(lock, [&] { return picture->state == Picture::Done; });
        return picture;
    }
};

// never destroyed: its threads wait on it until the process ends
Ahead& ahead() {
    static Ahead* a = new Ahead;
    return *a;
}

}  // namespace

// x2 = the job's first picture
int probe_job(Ctx* c, uint64_t, void*) {
    Ahead& a = ahead();
    if (!a.threads) return 0;
    for (uint64_t i = 0; i < kPictures; i++) {
        const uint64_t at = c->x[2] + i * kPictureSize;
        auto picture = std::make_shared<Picture>();
        if (!gather(at, picture->file)) break;  // an unused slot has no file
        if (!header(picture->file.data(), picture->file.size(), picture->info)) continue;
        picture->room = size_t(picture->info.width) * picture->info.height * 4;
        a.add(at, std::move(picture));
    }
    return 0;  // the game reads the header itself
}

// (x0 = where the bytes written go, x1 = the pixels, x2 = room there, x3 = the picture, x6 = bytes from row to row)
int decode_picture(Ctx* c, uint64_t, void*) {
    std::vector<uint8_t> file;
    if (!gather(c->x[3], file)) return 0;
    std::shared_ptr<Picture> picture = ahead().take(c->x[3], file);
    if (!picture) {
        picture = std::make_shared<Picture>();
        picture->file = std::move(file);
        picture->decode_now();
    }
    const uint64_t pitch = c->x[6], row = uint64_t(picture->info.width) * 4;
    // what this reader does not take, and what does not fit, is the game's to decode or refuse
    if (!picture->good || row > pitch || c->x[2] / pitch < picture->info.height) return 0;
    for (uint64_t y = 0; y < picture->info.height; y++)
        std::memcpy(reinterpret_cast<void*>(c->x[1] + y * pitch), picture->pixels.data() + y * row, row);
    wr64(c->x[0], pitch * picture->info.height);
    c->x[0] = 0;
    return 1;
}

}  // namespace smg::png
