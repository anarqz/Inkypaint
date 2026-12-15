// SPDX-License-Identifier: GPL-3.0-or-later
#include "cpu.h"

#include <array>

namespace {
// AArch64 CRC32 uses the reflected IEEE polynomial. The accumulator is
// passed through without the initial/final complement used by file formats.
constexpr auto table = [] {
    std::array<uint32_t, 256> entries{};
    for (uint32_t i = 0; i < entries.size(); ++i) {
        uint32_t value = i;
        for (unsigned bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ (0xedb88320u & (0u - (value & 1)));
        entries[i] = value;
    }
    return entries;
}();

template<unsigned Bytes>
uint32_t crc32_bytes(uint32_t acc, uint64_t value) {
    for (unsigned i = 0; i < Bytes; ++i) {
        acc = (acc >> 8) ^ table[(acc ^ value) & 0xff];
        value >>= 8;
    }
    return acc;
}
}

uint32_t crc32_8(uint32_t acc, uint64_t value) { return crc32_bytes<1>(acc, value); }
uint32_t crc32_16(uint32_t acc, uint64_t value) { return crc32_bytes<2>(acc, value); }
uint32_t crc32_32(uint32_t acc, uint64_t value) { return crc32_bytes<4>(acc, value); }
uint32_t crc32_64(uint32_t acc, uint64_t value) { return crc32_bytes<8>(acc, value); }
