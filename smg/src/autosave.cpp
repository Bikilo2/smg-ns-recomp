// SPDX-License-Identifier: GPL-3.0-or-later
// Copies of the save, taken by the game itself, so they also happen when it is started from Steam or past the launcher's
// window. They go beside the launcher's own backups, as auto-<date, UTC>/GameData.bin, and only those are ever removed.
// A copy holds what the game has saved by then; it does not make the game save.
#include "autosave.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace smg::autosave {
namespace {

namespace fs = std::filesystem;
constexpr const char* kFile = "GameData.bin";

fs::path data_dir() {
    const char* data = std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    if (data && *data == '/') return fs::path(data) / "SMGRecomp";
    return fs::path(home ? home : ".") / ".local/share/SMGRecomp";
}

// account/<user>/.../GameData.bin, not the runtime's working copies
fs::path current_save(const fs::path& account) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(account, ec), end; !ec && it != end; it.increment(ec)) {
        if (it.depth() >= 4 || it->path().filename().string().find(".work.") != std::string::npos) it.disable_recursion_pending();
        else if (it->path().filename() == kFile && it->is_regular_file(ec)) return it->path();
    }
    return {};
}

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// the automatic copies, oldest first: their names sort by date
std::vector<fs::path> copies(const fs::path& backups) {
    std::vector<fs::path> found;
    std::error_code ec;
    for (fs::directory_iterator it(backups, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().string().rfind("auto-", 0) == 0 && it->is_directory(ec)) found.push_back(it->path());
    std::sort(found.begin(), found.end());
    return found;
}

void take(const fs::path& root, std::size_t keep) {
    const fs::path save = current_save(root / "save/account"), backups = root / "save_backups";
    if (save.empty()) return;   // nothing saved yet
    const std::string now = read(save);
    if (now.empty()) return;
    std::vector<fs::path> have = copies(backups);
    if (!have.empty() && read(have.back() / kFile) == now) return;

    const std::time_t t = std::time(nullptr);
    std::tm utc{};
    gmtime_r(&t, &utc);
    char name[40];
    std::strftime(name, sizeof name, "auto-%Y-%m-%d_%H-%M-%S", &utc);
    const fs::path dir = backups / name;
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path partial = dir / "GameData.partial";
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        out.write(now.data(), static_cast<std::streamsize>(now.size()));
        if (!out) return;
    }
    fs::rename(partial, dir / kFile, ec);   // whole or not there
    if (ec) return;
    std::fprintf(stderr, "autosave: copied the save to %s\n", name);

    have = copies(backups);
    for (std::size_t i = 0; i + keep < have.size(); i++) {
        fs::remove(have[i] / kFile, ec);
        fs::remove(have[i], ec);   // only when empty: nothing else in it is touched
    }
}

}  // namespace

void start() {
    const char* every = std::getenv("SMG_AUTOSAVE_MINUTES");
    const double minutes = every ? std::atof(every) : 0;
    if (minutes <= 0) return;
    const char* count = std::getenv("SMG_AUTOSAVE_KEEP");
    const int keep = count ? std::atoi(count) : 0;
    std::thread([minutes, keep = static_cast<std::size_t>(keep > 0 ? keep : 10), root = data_dir()] {
        for (;;) {
            take(root, keep);
            std::this_thread::sleep_for(std::chrono::duration<double>(minutes * 60));
        }
    }).detach();
}

}  // namespace smg::autosave
