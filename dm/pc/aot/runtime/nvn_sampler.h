// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

#include <array>
#include <string_view>
#include <unordered_map>

namespace pc_aot {
struct SamplerState {
    uint8_t min_filter, mag_filter, wrap_s, wrap_t, wrap_r, compare_mode, compare_func, reduction;
    float min_lod, max_lod, lod_bias, anisotropy;
    std::array<float, 4> border;
};
static_assert(sizeof(SamplerState) == 40);

using SamplerDescriptors = std::unordered_map<uint64_t, std::unordered_map<uint32_t, SamplerState>>;
GuestFn nvn_sampler_override(std::string_view name);
} // namespace pc_aot
