// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "horizon_boot.h"

#include <cstring>
#include <stdexcept>

namespace pc_aot {
inline HorizonBoot &horizon(const Ctx *context) {
    return *static_cast<HorizonBoot *>(context->rt);
}

template<typename T> T read_guest(const Ctx *context, uint64_t address) {
    const auto input = horizon(context).arena.readable_prefix(address, sizeof(T));
    if (input.size() != sizeof(T)) throw std::runtime_error("Invalid guest input address");
    T value;
    std::memcpy(&value, input.data(), sizeof value);
    return value;
}

template<typename T> void write_guest(const Ctx *context, uint64_t address, T value) {
    const auto output = horizon(context).arena.writable(address, sizeof(T));
    if (output.empty()) throw std::runtime_error("Invalid guest output address");
    std::memcpy(output.data(), &value, sizeof value);
}

} // namespace pc_aot
