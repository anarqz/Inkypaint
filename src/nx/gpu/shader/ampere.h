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
    uint32_t tensor; /* refused for its tensor core matrix multiplies (HMMA), which the lowering doesn't emulate */
    char error[256];
} ShAmpereInfo;
/* Lower a bounded native instruction window to an 80-byte Maxwell header and
   scheduled instructions. source_header is 128 for graphics, 0 for compute.
   The destination is changed only on success. Unknown operations and mesh/task
   pseudo-instructions fail explicitly; no native bytes enter the Maxwell decoder. */
/* A native jump table (BRX) holds native PCs: byte offsets of 16-byte native instructions from the first one. The
   lowered code of a native instruction doesn't sit at a Maxwell address any formula gives from that, so a program
   with a computed branch has each native instruction's lowered code begin with this NOP, the instruction's native
   index in bits 20-35. The translator sends a lowered BRX to the NOP of the native PC its register holds
   (shader_native_target). */
#define SH_AMPERE_MARK           UINT64_C(0x50b0a5c000070f00)
#define SH_AMPERE_MARK_MASK      UINT64_C(0xfffffff0000fffff)
#define SH_AMPERE_IS_MARK(w)     (((w) & SH_AMPERE_MARK_MASK) == SH_AMPERE_MARK)
#define SH_AMPERE_MARK_INDEX(w)  ((uint32_t)((w) >> 20) & 0xffffu)
/* the nx2_tensor setting: how a program's tensor core multiplies (HMMA) are lowered. NULL refuses the program,
   "stub" makes each D = C, any other value emulates them */
const char* shader_ampere_tensor_mode(void);
int shader_ampere_lower(const uint8_t* source, uint32_t source_size, uint32_t source_header,
                        uint8_t* destination, uint32_t capacity, ShAmpereInfo* info);
#ifdef __cplusplus
}
#endif
#endif
