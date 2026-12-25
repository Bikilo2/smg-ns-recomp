// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <vector>

#include "nxrt/input_source.h"

// The list the runtime asks the player to choose from (choiceui: the amiibo file picker), shown over the game.
namespace smg::picker {
constexpr uint32_t kWidth = 1200, kHeight = 720;
// Window thread. start() once; apply() takes over the pad while a list is open and afterwards until every button is up.
void start();
void apply(nxrt::hid::NpadInput& pad);
// Any thread: the list as kWidth x kHeight pixels of R, G, B, A. False when no list is open. `pixels` is only written
// when the picture differs from the one `version` names.
bool picture(std::vector<uint32_t>& pixels, uint64_t& version);
}
