/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#ifndef SNX_SHADER_AMPERE_H
#define SNX_SHADER_AMPERE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint32_t bytes, source_bytes, texture_buffer, high_uniform_registers;
    uint32_t error_offset;
    char error[256];
} ShAmpereInfo;
/* Lower a bounded native instruction window to an 80-byte Maxwell header and
   scheduled instructions. source_header is 128 for graphics, 0 for compute.
   The destination is changed only on success. Unknown operations and mesh/task
   pseudo-instructions fail explicitly; no native bytes enter the Maxwell decoder. */
int shader_ampere_lower(const uint8_t* source, uint32_t source_size, uint32_t source_header,
                        uint8_t* destination, uint32_t capacity, ShAmpereInfo* info);
#ifdef __cplusplus
}
#endif
#endif
