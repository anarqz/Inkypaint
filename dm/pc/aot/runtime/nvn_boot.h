// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

namespace pc_aot {
void install_nvn_entry_points(GuestRuntime &runtime);
void nvn_bootstrap(Ctx *context);

// The synthetic call targets NVN entry points live at, and the name of the entry point an
// address stands for (nullptr when it is not one). The Windows crash handler prints the last
// NVN calls the faulting thread made, so a driver fault names the operation that reached it.
inline constexpr uint64_t NvnEntryBase = 0x7fffff0000;
const char *nvn_name_for_entry(uint64_t address);
} // namespace pc_aot
