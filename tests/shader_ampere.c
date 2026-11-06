/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/gpu/shader/ampere.h"
#include "common/utilities/endian.h"
#include <assert.h>
#include <string.h>

static void instruction(uint8_t* p, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    snx_st_le32(p, a); snx_st_le32(p + 4, b);
    snx_st_le32(p + 8, c); snx_st_le32(p + 12, d);
}
int main(void) {
    uint8_t source[512], output[512];
    ShAmpereInfo info;
    memset(source, 0xa5, sizeof source);
    memset(output, 0xcc, sizeof output);
    instruction(source + 128, 0x0000794d, 0, 0x03800000, 0); /* EXIT */
    assert(shader_ampere_lower(source, 144, 128, output, sizeof output, &info));
    assert(info.source_bytes == 144 && info.bytes == 104);
    assert(info.texture_buffer == UINT32_MAX && info.high_uniform_registers == 0);
    assert(!memcmp(source, output, 80));
    assert(snx_ld_le64(output + 80) == 0);
    assert(snx_ld_le64(output + 88) == UINT64_C(0xe30000000007000f));
    assert(snx_ld_le64(output + 96) == 0 && output[104] == 0xcc);
    /* The adapter also handles an in-place conversion without losing SPH. */
    assert(shader_ampere_lower(source, 144, 128, source, sizeof source, &info));
    for (unsigned i = 0; i < 80; i++) assert(source[i] == 0xa5);
    /* Published Eglantine return regression: MOV link, relative CALL, EXIT,
       RET. Scheduling words must not change the relocated call targets. */
    instruction(source, 0x00007802, 0x20, 0x00000f00, 0);
    instruction(source + 16, 0x00007944, 0x10, 0x03c00000, 0);
    instruction(source + 32, 0x0000794d, 0, 0x03800000, 0);
    instruction(source + 48, 0x00007950, 0xffffffc0, 0x03c3ffff, 0);
    assert(shader_ampere_lower(source, 64, 0, output, sizeof output, &info));
    assert(info.source_bytes == 64 && info.bytes > 104);
    for (unsigned i = 0; i < 80; i++) assert(output[i] == 0);
    assert(snx_ld_le64(output + 80) == 0 && snx_ld_le64(output + 112) == 0);
    assert(((snx_ld_le64(output + 96) >> 20) & 0xffffff) == 16); /* CALL reaches RET at 120 */
    assert(snx_ld_le64(output + info.bytes - 16) == UINT64_C(0xe32000000007000f));
    /* Failed captures/lowerings leave the caller's output untouched. */
    memset(output, 0xcc, sizeof output);
    assert(!shader_ampere_lower(source, 64, 0, output, 80, &info));
    assert(strstr(info.error, "exceeds") && info.bytes == 0 && output[0] == 0xcc);
    assert(!shader_ampere_lower(source, 16, 0, output, sizeof output, &info));
    assert(strstr(info.error, "does not end"));
    instruction(source, 0, 0, 0, 0);
    instruction(source + 16, 0x0000794d, 0, 0x03800000, 0);
    assert(!shader_ampere_lower(source, 32, 0, output, sizeof output, &info));
    assert(info.error[0] && info.error_offset == 0);
    instruction(source, 0x00007947, 0x7fffffff, 0, 0);
    assert(!shader_ampere_lower(source, 16, 0, output, sizeof output, &info));
    assert(strstr(info.error, "branch outside"));
    assert(!shader_ampere_lower(source, 16, 80, output, sizeof output, &info));
    for (unsigned i = 0; i < sizeof output; i++) assert(output[i] == 0xcc);
    /* A computed branch: BRX R2 (its table holds native PCs), two EXITs and the closing BRA to itself. Each native
       instruction's code begins with its marker, the BRX's offset taking the register as an address, so the marker
       of native instruction k is the k-th marker at the word its lowered code starts */
    instruction(source, 0x02007949, 0xfffffff0, 0x0383ffff, 0);
    instruction(source + 16, 0x0000794d, 0, 0x03800000, 0);
    instruction(source + 32, 0x0000794d, 0, 0x03800000, 0);
    instruction(source + 48, 0x00007947, 0xfffffff0, 0x0383ffff, 0);
    assert(shader_ampere_lower(source, 64, 0, output, sizeof output, &info));
    {
        /* output k (two a native instruction) is at word 11 + k + k / 3 */
        static const unsigned word[8] = {11, 12, 13, 15, 16, 17, 19, 20};
        for (unsigned k = 0; k < 4; k++) {
            uint64_t mark = snx_ld_le64(output + 8 * word[2 * k]);
            assert(SH_AMPERE_IS_MARK(mark) && SH_AMPERE_MARK_INDEX(mark) == k);
        }
        uint64_t brx = snx_ld_le64(output + 8 * word[1]);
        assert((brx >> 52) == 0xe25 && ((brx >> 8) & 0xff) == 2);
        /* the BRX's own offset makes the register a Maxwell address: next word + offset = the register's value */
        assert((int32_t)((uint32_t)(brx >> 20) << 8) >> 8 == -(int32_t)(8 * word[1] + 8));
        assert(snx_ld_le64(output + 8 * word[3]) == UINT64_C(0xe30000000007000f));
    }
    /* without a computed branch there are no markers */
    instruction(source, 0x0000794d, 0, 0x03800000, 0);
    assert(shader_ampere_lower(source, 16, 0, output, sizeof output, &info));
    assert(snx_ld_le64(output + 88) == UINT64_C(0xe30000000007000f));
    return 0;
}
