// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

namespace pc_aot {
void install_nvn_entry_points(GuestRuntime &runtime);
void nvn_bootstrap(Ctx *context);
} // namespace pc_aot
