// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

#include <string_view>

namespace pc_aot {

// Return override for nn::ldn::* local wireless symbols (used by Splatoon 3's Shoal).
GuestFn ldn_service_override(std::string_view name);

} // namespace pc_aot
