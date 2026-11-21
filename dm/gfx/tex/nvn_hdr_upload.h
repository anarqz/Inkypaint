#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Inspect integer bits so fast-math cannot assume that NaNs and infinities are absent.
enum { NVN_HDR_NONE, NVN_HDR_HALF, NVN_HDR_FLOAT, NVN_HDR_RG11B10 };
static inline uint32_t nvn_hdr_packed(uint32_t value) {
    const uint32_t r = 0x000007ffu, g = 0x003ff800u, b = 0xffc00000u;
    if ((value & 0x000007c0u) == 0x000007c0u) value &= ~r;
    if ((value & 0x003e0000u) == 0x003e0000u) value &= ~g;
    if ((value & 0xf8000000u) == 0xf8000000u) value &= ~b;
    return value;
}

static inline void nvn_hdr_sanitize_row(void *bytes, size_t size, unsigned mode) {
    uint8_t *p = bytes;
    if (mode == NVN_HDR_HALF) {
        for (size_t i = 0; i + 2 <= size; i += 2) {
            uint16_t v;
            memcpy(&v, p + i, sizeof v);
            if ((v & 0x7c00u) == 0x7c00u) memset(p + i, 0, sizeof v);
        }
    } else if (mode == NVN_HDR_FLOAT || mode == NVN_HDR_RG11B10) {
        for (size_t i = 0; i + 4 <= size; i += 4) {
            uint32_t v;
            memcpy(&v, p + i, sizeof v);
            if (mode == NVN_HDR_RG11B10) v = nvn_hdr_packed(v);
            else if ((v & 0x7f800000u) == 0x7f800000u) v = 0;
            memcpy(p + i, &v, sizeof v);
        }
    }
}
