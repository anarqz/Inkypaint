// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A minimal PNG encoder for 8-bit RGBA images: one IDAT whose zlib stream uses stored
// (uncompressed) deflate blocks. Large, but needs no compression library and is exact.
// Used for album screenshots (nn::album::SaveScreenshot hands linear RGBA8).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace pc_aot {

inline uint32_t png_crc32(const uint8_t *data, size_t size, uint32_t crc = 0) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int bit = 0; bit < 8; ++bit) v = (v >> 1) ^ (0xedb88320u & (0u - (v & 1u)));
            t[i] = v;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xffu] ^ (crc >> 8);
    return ~crc;
}

// The RGBA8 image (row stride width * 4) as a PNG file. force_opaque writes alpha 255
// (a game's framebuffer alpha is not meant to be seen). Empty on a bad size.
inline std::vector<uint8_t> encode_png_rgba(const uint8_t *rgba, uint32_t width, uint32_t height,
                                            bool force_opaque = true) {
    std::vector<uint8_t> png;
    if (!rgba || !width || !height || width > 0x4000 || height > 0x4000) return png;
    auto put32 = [&](uint32_t v) {
        png.push_back(uint8_t(v >> 24)); png.push_back(uint8_t(v >> 16));
        png.push_back(uint8_t(v >> 8)); png.push_back(uint8_t(v));
    };
    auto chunk = [&](const char type[4], const std::vector<uint8_t> &body) {
        put32(static_cast<uint32_t>(body.size()));
        const size_t start = png.size();
        png.insert(png.end(), type, type + 4);
        png.insert(png.end(), body.begin(), body.end());
        put32(png_crc32(png.data() + start, png.size() - start));
    };
    static constexpr uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    png.assign(signature, signature + 8);

    std::vector<uint8_t> ihdr(13);
    for (int i = 0; i < 4; ++i) {
        ihdr[i] = uint8_t(width >> (24 - 8 * i));
        ihdr[4 + i] = uint8_t(height >> (24 - 8 * i));
    }
    ihdr[8] = 8;  // bit depth
    ihdr[9] = 6;  // RGBA
    chunk("IHDR", ihdr);

    // Filtered scanlines (filter 0), then zlib: header, stored blocks, Adler-32.
    const size_t row = size_t(width) * 4 + 1;
    const size_t raw_size = row * height;
    std::vector<uint8_t> z;
    z.reserve(raw_size + raw_size / 65535 * 5 + 16);
    z.push_back(0x78);
    z.push_back(0x01);
    uint32_t a = 1, b = 0;
    size_t done = 0;
    std::vector<uint8_t> block;
    block.reserve(65535);
    size_t y = 0, x = 0; // position in the raw stream: row y, byte x within it
    while (done < raw_size) {
        const size_t n = std::min<size_t>(65535, raw_size - done);
        block.clear();
        while (block.size() < n) {
            if (x == 0) {
                block.push_back(0);
                x = 1;
            } else {
                const size_t take = std::min(n - block.size(), row - x);
                const uint8_t *src = rgba + y * size_t(width) * 4 + (x - 1);
                const size_t at = block.size();
                block.insert(block.end(), src, src + take);
                if (force_opaque) {
                    for (size_t i = 0; i < take; ++i)
                        if (((x - 1 + i) & 3) == 3) block[at + i] = 0xff;
                }
                x += take;
                if (x == row) { x = 0; ++y; }
            }
        }
        for (uint8_t v : block) {
            a = (a + v) % 65521u;
            b = (b + a) % 65521u;
        }
        done += n;
        z.push_back(done == raw_size ? 1 : 0);
        z.push_back(uint8_t(n));
        z.push_back(uint8_t(n >> 8));
        z.push_back(uint8_t(~n));
        z.push_back(uint8_t(~n >> 8));
        z.insert(z.end(), block.begin(), block.end());
    }
    const uint32_t adler = (b << 16) | a;
    z.push_back(uint8_t(adler >> 24)); z.push_back(uint8_t(adler >> 16));
    z.push_back(uint8_t(adler >> 8)); z.push_back(uint8_t(adler));
    chunk("IDAT", z);
    chunk("IEND", {});
    return png;
}

} // namespace pc_aot
