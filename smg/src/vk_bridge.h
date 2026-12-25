// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>

namespace smg::vk {
// Opens the window and routes the guest imports named here to the host Vulkan driver. Call before module_link_all().
bool install(const char* const* imports, std::size_t count);
}
