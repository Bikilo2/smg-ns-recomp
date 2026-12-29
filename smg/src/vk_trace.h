// SPDX-License-Identifier: GPL-3.0-or-later
// SMG_VK_TRACE=1: the last Vulkan calls, in vk_trace.txt beside the game's log. The file is a ring of lines mapped into
// memory: writing one costs no system call, and what was written stays when the game crashes or is killed. `sort` puts the
// lines in order. SMG_VK_TRACE=all writes every call to the log instead, which is very large and slows the game down.
#pragma once

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

namespace smg::vk {

class Trace {
public:
    static Trace& get() {
        static Trace t;
        return t;
    }
    bool on() const { return ring_ || all_; }

    __attribute__((format(printf, 2, 3))) void line(const char* format, ...) {
        char text[kLine];
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        const uint64_t n = next_.fetch_add(1, std::memory_order_relaxed);
        int at = std::snprintf(text, sizeof text, "%012llu %lld.%06ld ", static_cast<unsigned long long>(n),
                               static_cast<long long>(now.tv_sec), now.tv_nsec / 1000);
        va_list args;
        va_start(args, format);
        const int more = std::vsnprintf(text + at, sizeof text - at, format, args);
        va_end(args);
        at += more < 0 ? 0 : more;
        if (at > kLine - 1) at = kLine - 1;
        if (all_) {
            text[at] = '\n';
            std::fwrite(text, 1, at + 1, stderr);
            return;
        }
        std::memset(text + at, ' ', kLine - 1 - at);
        text[kLine - 1] = '\n';
        std::memcpy(ring_ + (n % kLines) * kLine, text, kLine);
    }

private:
    static constexpr int kLine = 128;
    static constexpr uint64_t kLines = 65536;   // 8 MB, the last dozen or so frames

    Trace() {
        const char* e = std::getenv("SMG_VK_TRACE");
        if (!e || !*e || !std::strcmp(e, "0")) return;
        if (!std::strcmp(e, "all")) {
            all_ = true;
            return;
        }
        const int fd = open("vk_trace.txt", O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) return;
        if (ftruncate(fd, kLines * kLine) == 0) {
            void* p = mmap(nullptr, kLines * kLine, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (p != MAP_FAILED) ring_ = static_cast<char*>(p);
        }
        close(fd);
    }

    char* ring_ = nullptr;
    bool all_ = false;
    std::atomic<uint64_t> next_{0};
};

}  // namespace smg::vk
