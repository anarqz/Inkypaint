// SPDX-License-Identifier: GPL-3.0-or-later
// Portable 2D LDR ASTC software decoder for desktop GPUs without hardware ASTC
// (e.g. NVIDIA GTX 1080 / RTX, AMD RDNA). GPUs with textureCompressionASTC_LDR
// bypass this decoder and upload ASTC blocks natively.
#include "astc.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace nvk {
namespace {

inline uint64_t bitrev64(uint64_t x) noexcept {
    x = ((x >> 1) & 0x5555555555555555ull) | ((x & 0x5555555555555555ull) << 1);
    x = ((x >> 2) & 0x3333333333333333ull) | ((x & 0x3333333333333333ull) << 2);
    x = ((x >> 4) & 0x0f0f0f0f0f0f0f0full) | ((x & 0x0f0f0f0f0f0f0f0full) << 4);
    x = ((x >> 8) & 0x00ff00ff00ff00ffull) | ((x & 0x00ff00ff00ff00ffull) << 8);
    x = ((x >> 16) & 0x0000ffff0000ffffull) | ((x & 0x0000ffff0000ffffull) << 16);
    return (x >> 32) | (x << 32);
}

inline uint32_t read_bits_u128(uint64_t lo, uint64_t hi, uint32_t bit_pos, uint32_t count) noexcept {
    if (!count || bit_pos >= 128u) return 0;
    const uint64_t mask = (count >= 32u) ? 0xffffffffull : ((1ull << count) - 1ull);
    if (bit_pos < 64u) {
        uint64_t v = lo >> bit_pos;
        if (bit_pos + count > 64u) v |= hi << (64u - bit_pos);
        return static_cast<uint32_t>(v & mask);
    }
    return static_cast<uint32_t>((hi >> (bit_pos - 64u)) & mask);
}

inline uint32_t read_bits(const uint8_t *b, uint32_t bit_pos, uint32_t count) noexcept {
    uint64_t lo = 0, hi = 0;
    std::memcpy(&lo, b, 8);
    std::memcpy(&hi, b + 8, 8);
    return read_bits_u128(lo, hi, bit_pos, count);
}

inline uint32_t read_bits_rev(const uint8_t *b, uint32_t bit_pos_from_top, uint32_t count) noexcept {
    uint64_t lo = 0, hi = 0;
    std::memcpy(&lo, b, 8);
    std::memcpy(&hi, b + 8, 8);
    return read_bits_u128(bitrev64(hi), bitrev64(lo), bit_pos_from_top, count);
}

uint8_t clamp8(int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); }

struct IseEncoding {
    uint8_t bits;
    uint8_t trits;
    uint8_t quints;
};

// ASTC BISE table for ranges 0..20 (max value = range).
constexpr IseEncoding IseTable[21] = {
    {1, 0, 0}, // 0: 2
    {0, 1, 0}, // 1: 3
    {2, 0, 0}, // 2: 4
    {0, 0, 1}, // 3: 5
    {1, 1, 0}, // 4: 6
    {3, 0, 0}, // 5: 8
    {1, 0, 1}, // 6: 10
    {2, 1, 0}, // 7: 12
    {4, 0, 0}, // 8: 16
    {2, 0, 1}, // 9: 20
    {3, 1, 0}, // 10: 24
    {5, 0, 0}, // 11: 32
    {3, 0, 1}, // 12: 40
    {4, 1, 0}, // 13: 48
    {6, 0, 0}, // 14: 64
    {4, 0, 1}, // 15: 80
    {5, 1, 0}, // 16: 96
    {7, 0, 0}, // 17: 128
    {5, 0, 1}, // 18: 160
    {6, 1, 0}, // 19: 192
    {8, 0, 0}, // 20: 256
};

uint32_t ise_bit_count(uint32_t count, uint32_t range_idx) {
    const auto &e = IseTable[range_idx];
    uint32_t bits = count * e.bits;
    if (e.trits) bits += (count * 8 + 4) / 5;
    if (e.quints) bits += (count * 7 + 2) / 3;
    return bits;
}

void decode_trit_block(uint32_t t, uint8_t out[5]) {
    uint32_t c = 0;
    if ((t & 0x1cu) == 0x1cu) {
        c = ((t & 0xe0u) >> 3) | (t & 3u);
        out[4] = out[3] = 2;
    } else {
        c = t & 0x1fu;
        const uint32_t middle = (t >> 5) & 3u;
        out[3] = middle == 3 ? t >> 7 : middle;
        out[4] = middle == 3 ? 2 : t >> 7;
    }
    if ((c & 3u) == 3u) {
        out[2] = 2; out[1] = c >> 4; out[0] = std::min((c >> 2) & 3u, 2u);
    } else if (((c >> 2) & 3u) == 3u) {
        out[2] = 2; out[1] = 2; out[0] = c & 3u;
    } else {
        out[2] = c >> 4; out[1] = (c >> 2) & 3u; out[0] = c & 3u;
    }
}

void decode_quint_block(uint32_t q, uint8_t out[3]) {
    const uint32_t upper = q >> 5;
    const bool extended = (q & 6u) == 6u;
    if (extended && upper == 0) {
        out[0] = out[1] = 4;
        out[2] = (q & 1u) ? 4 : (q >> 3) & 3u;
        return;
    }
    const uint32_t c = extended ? (q & 0x19u) | ((3u - upper) << 1) : q & 0x1fu;
    out[2] = extended ? 4 : upper;
    if ((c & 7u) == 5) {
        out[0] = c >> 3;
        out[1] = 4;
    } else {
        out[0] = c & 7u;
        out[1] = c >> 3;
    }
}

template<bool Reversed>
void decode_ise(const uint8_t *src, uint32_t bit_start, uint32_t count, uint32_t range_idx, uint8_t *out) {
    const auto &e = IseTable[range_idx];
    uint64_t lo = 0, hi = 0;
    std::memcpy(&lo, src, 8);
    std::memcpy(&hi, src + 8, 8);
    if constexpr (Reversed) {
        const uint64_t rlo = bitrev64(hi);
        const uint64_t rhi = bitrev64(lo);
        lo = rlo;
        hi = rhi;
    }
    auto get = [&](uint32_t pos, uint32_t n) -> uint32_t {
        return read_bits_u128(lo, hi, pos, n);
    };
    uint32_t pos = bit_start;
    if (!e.trits && !e.quints) {
        for (uint32_t i = 0; i < count; ++i) {
            out[i] = static_cast<uint8_t>(get(pos, e.bits));
            pos += e.bits;
        }
        return;
    }
    if (e.trits) {
        for (uint32_t i = 0; i < count; i += 5) {
            uint32_t m[5]{};
            uint32_t t = 0;
            static constexpr uint32_t tbits[5] = {2, 2, 1, 2, 1};
            static constexpr uint32_t tshift[5] = {0, 2, 4, 5, 7};
            for (uint32_t k = 0; k < 5 && i + k < count; ++k) {
                m[k] = get(pos, e.bits); pos += e.bits;
                t |= get(pos, tbits[k]) << tshift[k]; pos += tbits[k];
            }
            uint8_t tr[5]{};
            decode_trit_block(t, tr);
            for (uint32_t k = 0; k < 5 && i + k < count; ++k)
                out[i + k] = static_cast<uint8_t>((tr[k] << e.bits) | m[k]);
        }
        return;
    }
    for (uint32_t i = 0; i < count; i += 3) {
        uint32_t m[3]{};
        uint32_t q = 0;
        static constexpr uint32_t qbits[3] = {3, 2, 2};
        static constexpr uint32_t qshift[3] = {0, 3, 5};
        for (uint32_t k = 0; k < 3 && i + k < count; ++k) {
            m[k] = get(pos, e.bits); pos += e.bits;
            q |= get(pos, qbits[k]) << qshift[k]; pos += qbits[k];
        }
        uint8_t qu[3]{};
        decode_quint_block(q, qu);
        for (uint32_t k = 0; k < 3 && i + k < count; ++k)
            out[i + k] = static_cast<uint8_t>((qu[k] << e.bits) | m[k]);
    }
}

uint32_t replicate_bits(uint32_t value, uint32_t bits, uint32_t width) {
    uint32_t expanded = value;
    uint32_t filled = bits;
    while (filled < width) {
        expanded = (expanded << bits) | value;
        filled += bits;
    }
    return expanded >> (filled - width);
}

uint32_t unquantize_weight(uint32_t v, uint32_t range_idx) {
    const uint32_t bits = IseTable[range_idx].bits;
    const uint32_t u = v >> 1;
    uint32_t bias = 0;
    uint32_t factor = 0;
    switch (range_idx) {
    case 1: return std::array{0u, 32u, 64u}[v];
    case 3: return std::array{0u, 16u, 32u, 48u, 64u}[v];
    case 4: factor = 50; break;
    case 6: factor = 28; break;
    case 7: factor = 23; bias = (u & 1u) * 0x45u; break;
    case 9: factor = 13; bias = (u & 1u) * 0x42u; break;
    case 10: factor = 11; bias = ((u & 3u) << 5) | (u & 3u); break;
    default: {
        const uint32_t weight = replicate_bits(v, bits, 6);
        return weight + (weight > 32);
    }
    }
    const uint32_t mask = (v & 1u) ? 0x7fu : 0u;
    const uint32_t weight = (mask & 0x20u) | ((((v >> bits) * factor + bias) ^ mask) >> 2);
    return weight + (weight > 32);
}

uint8_t unquantize_color(uint32_t v, uint32_t range_idx) {
    const uint32_t bits = IseTable[range_idx].bits;
    const uint32_t upper = bits ? (v & ((1u << bits) - 1)) >> 1 : 0;
    uint32_t bias = 0;
    uint32_t factor = 0;
    switch (range_idx) {
    case 4: factor = 204; break;
    case 6: factor = 113; break;
    case 7: factor = 93; bias = upper * 0x116u; break;
    case 9: factor = 54; bias = upper * 0x10cu; break;
    case 10: factor = 44; bias = (upper << 7) | (upper << 2) | upper; break;
    case 12: factor = 26; bias = (upper << 7) | (upper << 1) | (upper >> 1); break;
    case 13: factor = 22; bias = (upper << 6) | upper; break;
    case 15: factor = 13; bias = (upper << 6) | (upper >> 1); break;
    case 16: factor = 11; bias = (upper << 5) | (upper >> 2); break;
    case 18: factor = 6; bias = (upper << 5) | (upper >> 3); break;
    case 19: factor = 5; bias = (upper << 4) | (upper >> 4); break;
    default: return static_cast<uint8_t>(replicate_bits(v, bits, 8));
    }
    const uint32_t mask = (v & 1u) ? 0x1ffu : 0u;
    return static_cast<uint8_t>((mask & 0x80u) | ((((v >> bits) * factor + bias) ^ mask) >> 2));
}

uint32_t hash52(uint32_t p) {
    p ^= p >> 15; p -= p << 17; p += p << 7; p += p << 4;
    p ^= p >> 5;  p += p << 16; p ^= p >> 7; p ^= p >> 3;
    p ^= p << 6;  p ^= p >> 17;
    return p;
}

uint32_t select_partition(uint32_t seed, uint32_t x, uint32_t y, uint32_t partitions, bool small_block) {
    if (partitions <= 1) return 0;
    if (small_block) { x <<= 1; y <<= 1; }
    seed += (partitions - 1) * 1024;
    const uint32_t rnum = hash52(seed);
    const uint32_t seed_shift = (seed & 2) ? 4 : 5;
    const uint32_t partition_shift = (partitions == 3) ? 6 : 5;
    const uint32_t sx = (seed & 1) ? seed_shift : partition_shift;
    const uint32_t sy = (seed & 1) ? partition_shift : seed_shift;
    uint32_t best = 0;
    uint32_t winner = 0;
    for (uint32_t p = 0; p < partitions; ++p) {
        const uint32_t cx = (rnum >> (p * 8)) & 0xfu;
        const uint32_t cy = (rnum >> (p * 8 + 4)) & 0xfu;
        const uint32_t score = (((cx * cx) >> sx) * x + ((cy * cy) >> sy) * y +
                                (rnum >> (14 - p * 4))) & 0x3fu;
        if (score > best) {
            best = score;
            winner = p;
        }
    }
    return winner;
}

void decode_endpoints(uint32_t mode, const uint8_t *v, uint8_t e0[4], uint8_t e1[4]) {
    auto blue_contract = [](int r, int g, int b, int a, uint8_t out[4]) {
        out[0] = clamp8((r + b) >> 1);
        out[1] = clamp8((g + b) >> 1);
        out[2] = clamp8(b);
        out[3] = clamp8(a);
    };
    auto bit_transfer = [](int &a, int &b) {
        b >>= 1; b |= (a & 0x80);
        a >>= 1; a &= 0x3f;
        if (a & 0x20) a -= 0x40;
    };
    switch (mode) {
    case 0: // LDR Luminance direct
        e0[0] = e0[1] = e0[2] = v[0]; e0[3] = 255;
        e1[0] = e1[1] = e1[2] = v[1]; e1[3] = 255;
        break;
    case 1: { // LDR Luminance base+offset
        const int l0 = (v[0] >> 2) | (v[1] & 0xc0);
        int l1 = l0 + (v[1] & 0x3f);
        if (l1 > 255) l1 = 255;
        e0[0] = e0[1] = e0[2] = clamp8(l0); e0[3] = 255;
        e1[0] = e1[1] = e1[2] = clamp8(l1); e1[3] = 255;
        break;
    }
    case 4: // LDR Luminance+Alpha direct
        e0[0] = e0[1] = e0[2] = v[0]; e0[3] = v[2];
        e1[0] = e1[1] = e1[2] = v[1]; e1[3] = v[3];
        break;
    case 5: { // LDR Luminance+Alpha base+offset
        int v0 = v[0], v1 = v[1], v2 = v[2], v3 = v[3];
        bit_transfer(v1, v0);
        bit_transfer(v3, v2);
        e0[0] = e0[1] = e0[2] = clamp8(v0); e0[3] = clamp8(v2);
        e1[0] = e1[1] = e1[2] = clamp8(v0 + v1); e1[3] = clamp8(v2 + v3);
        break;
    }
    case 6: // LDR RGB base+scale
        e0[0] = clamp8((v[0] * v[3]) >> 8);
        e0[1] = clamp8((v[1] * v[3]) >> 8);
        e0[2] = clamp8((v[2] * v[3]) >> 8);
        e0[3] = 255;
        e1[0] = v[0]; e1[1] = v[1]; e1[2] = v[2]; e1[3] = 255;
        break;
    case 8: // LDR RGB direct
        if (int(v[1]) + v[3] + v[5] >= int(v[0]) + v[2] + v[4]) {
            e0[0] = v[0]; e0[1] = v[2]; e0[2] = v[4]; e0[3] = 255;
            e1[0] = v[1]; e1[1] = v[3]; e1[2] = v[5]; e1[3] = 255;
        } else {
            blue_contract(v[1], v[3], v[5], 255, e0);
            blue_contract(v[0], v[2], v[4], 255, e1);
        }
        break;
    case 9: { // LDR RGB base+offset
        int v0 = v[0], v1 = v[1], v2 = v[2], v3 = v[3], v4 = v[4], v5 = v[5];
        bit_transfer(v1, v0); bit_transfer(v3, v2); bit_transfer(v5, v4);
        if (v1 + v3 + v5 >= 0) {
            e0[0] = clamp8(v0); e0[1] = clamp8(v2); e0[2] = clamp8(v4); e0[3] = 255;
            e1[0] = clamp8(v0 + v1); e1[1] = clamp8(v2 + v3); e1[2] = clamp8(v4 + v5); e1[3] = 255;
        } else {
            blue_contract(v0 + v1, v2 + v3, v4 + v5, 255, e0);
            blue_contract(v0, v2, v4, 255, e1);
        }
        break;
    }
    case 10: // LDR RGB base+scale + two A
        e0[0] = clamp8((v[0] * v[3]) >> 8);
        e0[1] = clamp8((v[1] * v[3]) >> 8);
        e0[2] = clamp8((v[2] * v[3]) >> 8);
        e0[3] = v[4];
        e1[0] = v[0]; e1[1] = v[1]; e1[2] = v[2]; e1[3] = v[5];
        break;
    case 12: // LDR RGBA direct
        if (int(v[1]) + v[3] + v[5] >= int(v[0]) + v[2] + v[4]) {
            e0[0] = v[0]; e0[1] = v[2]; e0[2] = v[4]; e0[3] = v[6];
            e1[0] = v[1]; e1[1] = v[3]; e1[2] = v[5]; e1[3] = v[7];
        } else {
            blue_contract(v[1], v[3], v[5], v[7], e0);
            blue_contract(v[0], v[2], v[4], v[6], e1);
        }
        break;
    case 13: { // LDR RGBA base+offset
        int v0 = v[0], v1 = v[1], v2 = v[2], v3 = v[3], v4 = v[4], v5 = v[5], v6 = v[6], v7 = v[7];
        bit_transfer(v1, v0); bit_transfer(v3, v2); bit_transfer(v5, v4); bit_transfer(v7, v6);
        if (v1 + v3 + v5 >= 0) {
            e0[0] = clamp8(v0); e0[1] = clamp8(v2); e0[2] = clamp8(v4); e0[3] = clamp8(v6);
            e1[0] = clamp8(v0 + v1); e1[1] = clamp8(v2 + v3); e1[2] = clamp8(v4 + v5); e1[3] = clamp8(v6 + v7);
        } else {
            blue_contract(v0 + v1, v2 + v3, v4 + v5, v6 + v7, e0);
            blue_contract(v0, v2, v4, v6, e1);
        }
        break;
    }
    default: // Fallback neutral gray for HDR-only modes
        e0[0] = e0[1] = e0[2] = v[0]; e0[3] = 255;
        e1[0] = e1[1] = e1[2] = v[1]; e1[3] = 255;
        break;
    }
}

} // namespace

VkFormat astc_native_vk_format(uint32_t nvn_format, bool &out_srgb) {
    static constexpr VkFormat unorm[14] = {
        VK_FORMAT_ASTC_4x4_UNORM_BLOCK,   VK_FORMAT_ASTC_5x4_UNORM_BLOCK,
        VK_FORMAT_ASTC_5x5_UNORM_BLOCK,   VK_FORMAT_ASTC_6x5_UNORM_BLOCK,
        VK_FORMAT_ASTC_6x6_UNORM_BLOCK,   VK_FORMAT_ASTC_8x5_UNORM_BLOCK,
        VK_FORMAT_ASTC_8x6_UNORM_BLOCK,   VK_FORMAT_ASTC_8x8_UNORM_BLOCK,
        VK_FORMAT_ASTC_10x5_UNORM_BLOCK,  VK_FORMAT_ASTC_10x6_UNORM_BLOCK,
        VK_FORMAT_ASTC_10x8_UNORM_BLOCK,  VK_FORMAT_ASTC_10x10_UNORM_BLOCK,
        VK_FORMAT_ASTC_12x10_UNORM_BLOCK, VK_FORMAT_ASTC_12x12_UNORM_BLOCK,
    };
    static constexpr VkFormat srgb[14] = {
        VK_FORMAT_ASTC_4x4_SRGB_BLOCK,    VK_FORMAT_ASTC_5x4_SRGB_BLOCK,
        VK_FORMAT_ASTC_5x5_SRGB_BLOCK,    VK_FORMAT_ASTC_6x5_SRGB_BLOCK,
        VK_FORMAT_ASTC_6x6_SRGB_BLOCK,    VK_FORMAT_ASTC_8x5_SRGB_BLOCK,
        VK_FORMAT_ASTC_8x6_SRGB_BLOCK,    VK_FORMAT_ASTC_8x8_SRGB_BLOCK,
        VK_FORMAT_ASTC_10x5_SRGB_BLOCK,   VK_FORMAT_ASTC_10x6_SRGB_BLOCK,
        VK_FORMAT_ASTC_10x8_SRGB_BLOCK,   VK_FORMAT_ASTC_10x10_SRGB_BLOCK,
        VK_FORMAT_ASTC_12x10_SRGB_BLOCK,  VK_FORMAT_ASTC_12x12_SRGB_BLOCK,
    };
    if (nvn_format >= 0x79 && nvn_format <= 0x86) {
        out_srgb = false;
        return unorm[nvn_format - 0x79];
    }
    if (nvn_format >= 0x87 && nvn_format <= 0x94) {
        out_srgb = true;
        return srgb[nvn_format - 0x87];
    }
    out_srgb = false;
    return VK_FORMAT_UNDEFINED;
}

void decode_astc_block_2d(const uint8_t block[16], uint32_t bw, uint32_t bh,
                          bool srgb, uint8_t *out_rgba) {
    const uint32_t mode = read_bits(block, 0, 11);

    // Void-extent (constant-color) block: bits [8:0] == 0x1fc.
    if ((mode & 0x1ffu) == 0x1fcu) {
        const uint8_t r = static_cast<uint8_t>(read_bits(block, 64, 16) >> 8);
        const uint8_t g = static_cast<uint8_t>(read_bits(block, 80, 16) >> 8);
        const uint8_t b = static_cast<uint8_t>(read_bits(block, 96, 16) >> 8);
        const uint8_t a = static_cast<uint8_t>(read_bits(block, 112, 16) >> 8);
        for (uint32_t i = 0; i < bw * bh; ++i) {
            out_rgba[i * 4 + 0] = r;
            out_rgba[i * 4 + 1] = g;
            out_rgba[i * 4 + 2] = b;
            out_rgba[i * 4 + 3] = a;
        }
        return;
    }

    // Decode weight grid dimensions, range, and dual-plane flag from bits [10:0].
    uint32_t gw = 0, gh = 0, r_lo = 0, h = 0, dual_plane = 0;
    const uint32_t b01 = mode & 3u;
    if (b01 == 0) {
        r_lo = ((mode >> 4) & 1u) | (((mode >> 2) & 3u) << 1);
        const uint32_t sel = (mode >> 7) & 3u;
        const uint32_t a = (mode >> 5) & 3u;
        h = (mode >> 9) & 1u;
        dual_plane = (mode >> 10) & 1u;
        if (sel == 0) { gw = 12; gh = a + 2; }
        else if (sel == 1) { gw = a + 2; gh = 12; }
        else if (sel == 2) { gw = a + 6; gh = ((mode >> 9) & 3u) + 6; h = 0; dual_plane = 0; }
        else if (a < 2) { gw = a == 0 ? 6 : 10; gh = a == 0 ? 10 : 6; }
    } else {
        r_lo = ((mode >> 4) & 1u) | (b01 << 1);
        const uint32_t a = (mode >> 5) & 3u;
        const uint32_t b = (mode >> 7) & 3u;
        h = (mode >> 9) & 1u;
        dual_plane = (mode >> 10) & 1u;
        const uint32_t sel = (mode >> 2) & 3u;
        if (sel == 0) { gw = b + 4; gh = a + 2; }
        else if (sel == 1) { gw = b + 8; gh = a + 2; }
        else if (sel == 2) { gw = a + 2; gh = b + 8; }
        else if ((b & 2u) == 0) { gw = a + 2; gh = (b & 1u) + 6; }
        else { gw = (b & 1u) + 2; gh = a + 2; }
    }

    const uint32_t weight_range_idx = (h ? 6u : 0u) + (r_lo >= 2 ? r_lo - 2 : 0);
    const uint32_t weight_count = gw * gh * (dual_plane ? 2u : 1u);
    if (r_lo < 2 || !gw || !gh || gw > bw || gh > bh || weight_count > 64 || weight_range_idx >= 12) {
        std::memset(out_rgba, 0, bw * bh * 4);
        return;
    }
    const uint32_t weight_bits = ise_bit_count(weight_count, weight_range_idx);
    if (weight_bits < 24 || weight_bits > 96) {
        std::memset(out_rgba, 0, bw * bh * 4);
        return;
    }

    const uint32_t partitions = read_bits(block, 11, 2) + 1;
    if (partitions == 4 && dual_plane) {
        std::memset(out_rgba, 0, bw * bh * 4);
        return;
    }
    uint32_t config_pos = 13;
    uint32_t part_seed = 0;
    uint32_t cem[4]{};
    uint32_t cem_values = 0;
    uint32_t extra_cem_bits = 0;
    if (partitions == 1) {
        cem[0] = read_bits(block, config_pos, 4);
        config_pos += 4;
        cem_values = ((cem[0] >> 2) + 1) * 2;
    } else {
        part_seed = read_bits(block, config_pos, 10);
        config_pos += 10;
        const uint32_t base_cem = read_bits(block, config_pos, 6);
        config_pos += 6;
        if ((base_cem & 3u) == 0) {
            const uint32_t shared = base_cem >> 2;
            for (uint32_t p = 0; p < partitions; ++p) {
                cem[p] = shared;
                cem_values += ((shared >> 2) + 1) * 2;
            }
        } else {
            // Khronos ASTC C.2.11: mixed-class multi-partition CEM stores (3*partitions - 4)
            // extra bits immediately below the weight stream.
            const uint32_t base_class = (base_cem & 3u) - 1;
            extra_cem_bits = 3u * partitions - 4u;
            const uint32_t hi_bits = (128u >= weight_bits + extra_cem_bits)
                ? read_bits(block, 128u - weight_bits - extra_cem_bits, extra_cem_bits) : 0u;
            const uint32_t cm = (base_cem >> 2) | (hi_bits << 4);
            for (uint32_t p = 0; p < partitions; ++p) {
                const uint32_t c = base_class + ((cm >> p) & 1u);
                const uint32_t m = (cm >> (partitions + 2u * p)) & 3u;
                cem[p] = (c << 2) | m;
                cem_values += (c + 1) * 2;
            }
        }
    }

    uint32_t ccs = 0;
    uint32_t extra_bits = extra_cem_bits;
    if (dual_plane) {
        extra_bits += 2;
        if (128u >= weight_bits + extra_bits)
            ccs = read_bits(block, 128u - weight_bits - extra_bits, 2);
    }
    const uint32_t avail_color_bits = (128u > config_pos + weight_bits + extra_bits)
        ? (128u - config_pos - weight_bits - extra_bits) : 0u;
    if (cem_values == 0 || cem_values > 18 || avail_color_bits == 0) {
        std::memset(out_rgba, 0, bw * bh * 4);
        return;
    }

    // Find highest BISE range whose color bits fit in avail_color_bits.
    uint32_t color_range = 0;
    for (uint32_t r = 20; r >= 4; --r) {
        if (ise_bit_count(cem_values, r) <= avail_color_bits) {
            color_range = r;
            break;
        }
    }
    if (!color_range) {
        std::memset(out_rgba, 0, bw * bh * 4);
        return;
    }

    uint8_t raw_colors[24]{};
    decode_ise<false>(block, config_pos, cem_values, color_range, raw_colors);
    for (uint32_t i = 0; i < cem_values; ++i)
        raw_colors[i] = unquantize_color(raw_colors[i], color_range);

    uint8_t ep0[4][4]{}, ep1[4][4]{};
    uint32_t off = 0;
    for (uint32_t p = 0; p < partitions; ++p) {
        decode_endpoints(cem[p], raw_colors + off, ep0[p], ep1[p]);
        off += ((cem[p] >> 2) + 1) * 2;
    }

    uint8_t raw_weights[64]{};
    decode_ise<true>(block, 0, weight_count, weight_range_idx, raw_weights);
    uint32_t wgrid[64]{};
    for (uint32_t i = 0; i < weight_count; ++i)
        wgrid[i] = unquantize_weight(raw_weights[i], weight_range_idx);

    const uint32_t ds = (1024u + bw / 2u) / std::max(bw - 1u, 1u);
    const uint32_t dt = (1024u + bh / 2u) / std::max(bh - 1u, 1u);
    const uint32_t stride = dual_plane ? 2u : 1u;
    const bool small_block = (bw * bh) < 31u;

    for (uint32_t y = 0; y < bh; ++y) {
        const uint32_t ct = dt * y;
        const uint32_t gt = (ct * (gh - 1) + 32) >> 6;
        const uint32_t js = gt >> 4;
        const uint32_t ft = gt & 0xfu;
        const uint32_t js1 = std::min(js + 1, gh - 1);
        for (uint32_t x = 0; x < bw; ++x) {
            const uint32_t cs = ds * x;
            const uint32_t gs = (cs * (gw - 1) + 32) >> 6;
            const uint32_t is = gs >> 4;
            const uint32_t fs = gs & 0xfu;
            const uint32_t is1 = std::min(is + 1, gw - 1);

            const uint32_t w11 = (fs * ft + 8) >> 4;
            const uint32_t w10 = ft - w11;
            const uint32_t w01 = fs - w11;
            const uint32_t w00 = 16 - fs - ft + w11;

            auto sample_weight = [&](uint32_t plane) -> uint32_t {
                const uint32_t p00 = wgrid[(js * gw + is) * stride + plane];
                const uint32_t p01 = wgrid[(js * gw + is1) * stride + plane];
                const uint32_t p10 = wgrid[(js1 * gw + is) * stride + plane];
                const uint32_t p11 = wgrid[(js1 * gw + is1) * stride + plane];
                return (p00 * w00 + p01 * w01 + p10 * w10 + p11 * w11 + 8) >> 4;
            };

            const uint32_t w0 = sample_weight(0);
            const uint32_t w1 = dual_plane ? sample_weight(1) : w0;
            const uint32_t part = select_partition(part_seed, x, y, partitions, small_block);
            uint8_t *dst = out_rgba + (y * bw + x) * 4;
            for (uint32_t ch = 0; ch < 4; ++ch) {
                const uint32_t w = (dual_plane && ch == ccs) ? w1 : w0;
                const uint32_t e0 = ep0[part][ch];
                const uint32_t e1 = ep1[part][ch];
                const uint32_t c0 = (e0 << 8) | (srgb ? 0x80u : e0);
                const uint32_t c1 = (e1 << 8) | (srgb ? 0x80u : e1);
                dst[ch] = static_cast<uint8_t>((c0 * (64u - w) + c1 * w + 32u) >> 14);
            }
        }
    }
}

namespace {

void decode_astc_rows(const uint8_t *blocks, uint32_t width, uint32_t height,
                      uint32_t bw, uint32_t bh, bool srgb, uint8_t *out_rgba,
                      uint32_t bx_count, uint32_t by_begin, uint32_t by_end) {
    std::array<uint8_t, 12 * 12 * 4> tile{};
    for (uint32_t by = by_begin; by < by_end; ++by) {
        const uint32_t copy_h = std::min(bh, height - by * bh);
        for (uint32_t bx = 0; bx < bx_count; ++bx) {
            const uint8_t *blk = blocks + (size_t(by) * bx_count + bx) * 16;
            decode_astc_block_2d(blk, bw, bh, srgb, tile.data());
            const uint32_t copy_w = std::min(bw, width - bx * bw);
            for (uint32_t ty = 0; ty < copy_h; ++ty) {
                const uint32_t dy = by * bh + ty;
                const uint32_t dx = bx * bw;
                std::memcpy(out_rgba + (size_t(dy) * width + dx) * 4,
                            tile.data() + size_t(ty) * bw * 4,
                            size_t(copy_w) * 4);
            }
        }
    }
}

class AstcDecodePool {
public:
    AstcDecodePool() {
        const unsigned hw = std::thread::hardware_concurrency();
        const unsigned n = (hw > 2) ? std::min(hw - 1u, 4u) : 0u;
        workers_.reserve(n);
        for (unsigned i = 0; i < n; ++i) {
            workers_.emplace_back([this] { worker_loop(); });
        }
    }
    ~AstcDecodePool() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto &t : workers_) {
            if (t.joinable()) t.join();
        }
    }
    void run(const uint8_t *blocks, uint32_t width, uint32_t height,
             uint32_t bw, uint32_t bh, bool srgb, uint8_t *out_rgba,
             uint32_t bx_count, uint32_t by_count) {
        if (workers_.empty() || by_count < 8) {
            decode_astc_rows(blocks, width, height, bw, bh, srgb, out_rgba, bx_count, 0, by_count);
            return;
        }
        std::unique_lock call_lock(call_mutex_);
        {
            std::lock_guard lock(mutex_);
            job_ = {blocks, width, height, bw, bh, srgb, out_rgba, bx_count, by_count};
            next_row_.store(0, std::memory_order_relaxed);
            active_workers_ = workers_.size();
            ++generation_;
        }
        cv_.notify_all();
        drain_rows();
        std::unique_lock lock(mutex_);
        done_cv_.wait(lock, [this] { return active_workers_ == 0; });
    }

private:
    struct Job {
        const uint8_t *blocks = nullptr;
        uint32_t width = 0, height = 0, bw = 0, bh = 0;
        bool srgb = false;
        uint8_t *out_rgba = nullptr;
        uint32_t bx_count = 0, by_count = 0;
    };
    void drain_rows() {
        constexpr uint32_t kChunk = 4;
        for (;;) {
            const uint32_t r0 = next_row_.fetch_add(kChunk, std::memory_order_relaxed);
            if (r0 >= job_.by_count) break;
            const uint32_t r1 = std::min(r0 + kChunk, job_.by_count);
            decode_astc_rows(job_.blocks, job_.width, job_.height, job_.bw, job_.bh,
                             job_.srgb, job_.out_rgba, job_.bx_count, r0, r1);
        }
    }
    void worker_loop() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [&] { return stop_ || generation_ != seen; });
                if (stop_) return;
                seen = generation_;
            }
            drain_rows();
            {
                std::lock_guard lock(mutex_);
                if (--active_workers_ == 0) done_cv_.notify_one();
            }
        }
    }

    std::mutex call_mutex_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable done_cv_;
    std::vector<std::thread> workers_;
    Job job_{};
    std::atomic<uint32_t> next_row_{0};
    size_t active_workers_ = 0;
    uint64_t generation_ = 0;
    bool stop_ = false;
};

} // namespace

bool decode_astc_image_2d(std::span<const uint8_t> blocks, uint32_t width, uint32_t height,
                          uint32_t bw, uint32_t bh, bool srgb, std::span<uint8_t> out_rgba) {
    if (!bw || !bh || !width || !height) return false;
    const uint32_t bx_count = (width + bw - 1) / bw;
    const uint32_t by_count = (height + bh - 1) / bh;
    if (blocks.size() < size_t(bx_count) * by_count * 16 || out_rgba.size() < size_t(width) * height * 4)
        return false;

    if (uint64_t(bx_count) * by_count >= 512) {
        static AstcDecodePool pool;
        pool.run(blocks.data(), width, height, bw, bh, srgb, out_rgba.data(), bx_count, by_count);
    } else {
        decode_astc_rows(blocks.data(), width, height, bw, bh, srgb, out_rgba.data(), bx_count, 0, by_count);
    }
    return true;
}

} // namespace nvk
