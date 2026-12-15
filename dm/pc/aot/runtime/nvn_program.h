// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"
#include "nvn_backend.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace pc_aot {

// Compute the canonical 8-byte nxnative shader key (first 8 bytes of SHA-256 over
// the NVN1/NVN2 control header + code area), matching hle_nvn.c and shader_split.py.
bool nvn_compute_shader_key(std::span<const uint8_t> control, std::span<const uint8_t> code,
                            std::array<uint8_t, 8> &out_key);

// Extract NVNshaderStage from a Maxwell/Ampere control + code header.
uint32_t nvn_detect_shader_stage(std::span<const uint8_t> control, std::span<const uint8_t> code);

// Query control/code lengths from a control header prefix (at least 0x708 bytes for NVN1, 0x48 for NVN2).
bool nvn_shader_control_lengths(std::span<const uint8_t> control, uint32_t &out_ctl_len,
                                uint32_t &out_code_len, bool &out_nvn2);

GuestFn nvn_program_override(std::string_view name);
GuestFn nvn_event_override(std::string_view name);

} // namespace pc_aot
