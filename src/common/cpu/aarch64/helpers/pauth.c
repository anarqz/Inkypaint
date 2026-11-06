/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* FEAT_PAuth's arithmetic, written from the Arm ARM's pseudocode (shared/functions/pac): ComputePAC is QARMA5,
   QARMA-64 with the sigma2 S-box and five rounds, and AddPAC, Auth and Strip place its code in a pointer.
   Included by cpu_helpers.c (after cpu.h) and by tests/llvm_pauth.c.

   The EL0-only CPU model keeps the address keys disabled (SCTLR_EL1.EnIA and the rest clear), so the generated code
   leaves PAC and AUT alone and strips inline (ir_int.c). PACGA is not gated by those controls: it always computes
   its code, with the model's APGAKey, which is zero and immutable at EL0. AddPAC, Auth and Strip take the key and
   the translation regime (the virtual address size and TBI) as arguments, for a model that enables the keys. */
#ifndef SNX_HELPERS_PAUTH_C
#define SNX_HELPERS_PAUTH_C

/* the 4-bit cells: cell i is bits 4i+3..4i */
static unsigned snx_pauth_cell(u64 value, unsigned i) { return (unsigned)(value >> (4 * i)) & 0xfu; }

/* PACCellShuffle: output cell i is input cell snx_pauth_shuffle[i]; PACCellInvShuffle the inverse */
static const unsigned char snx_pauth_shuffle[16] = {13, 6, 11, 0, 7, 12, 1, 10, 8, 3, 14, 5, 2, 9, 4, 15};
static const unsigned char snx_pauth_inv_shuffle[16] = {3, 6, 12, 9, 14, 11, 1, 4, 8, 13, 7, 2, 5, 0, 10, 15};
/* PACSub and PACInvSub: QARMA's sigma2 and its inverse */
static const unsigned char snx_pauth_sub[16] = {11, 6, 8, 15, 12, 0, 9, 14, 3, 7, 4, 5, 13, 2, 1, 10};
static const unsigned char snx_pauth_inv_sub[16] = {5, 14, 13, 8, 10, 11, 1, 9, 2, 6, 15, 0, 4, 12, 7, 3};
/* TweakShuffle: output cell i is input cell snx_pauth_tweak[i], through TweakCellRot where bit i of
   snx_pauth_tweak_rot is set */
static const unsigned char snx_pauth_tweak[16] = {4, 5, 6, 7, 11, 2, 3, 8, 12, 13, 14, 15, 0, 1, 10, 9};
#define SNX_PAUTH_TWEAK_ROT 0xd894u /* cells 2, 4, 7, 11, 12, 14 and 15 */

static u64 snx_pauth_permute(u64 in, const unsigned char* from) {
    u64 out = 0;
    for (unsigned i = 0; i < 16; ++i) out |= (u64)snx_pauth_cell(in, from[i]) << (4 * i);
    return out;
}
static u64 snx_pauth_substitute(u64 in, const unsigned char* box) {
    u64 out = 0;
    for (unsigned i = 0; i < 16; ++i) out |= (u64)box[snx_pauth_cell(in, i)] << (4 * i);
    return out;
}

/* RotCell: a cell rotated left by 1 or 2 */
static unsigned snx_pauth_rot(unsigned cell, unsigned amount) { return ((cell << amount) | (cell >> (4 - amount))) & 0xfu; }

/* PACMult: each column (cells i, i+4, i+8, i+12) multiplied by QARMA's involutory matrix circ(0, rho, rho^2, rho) */
static u64 snx_pauth_mult(u64 in) {
    u64 out = 0;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned c0 = snx_pauth_cell(in, i), c4 = snx_pauth_cell(in, i + 4);
        unsigned c8 = snx_pauth_cell(in, i + 8), c12 = snx_pauth_cell(in, i + 12);
        unsigned t0 = snx_pauth_rot(c8, 1) ^ snx_pauth_rot(c4, 2) ^ snx_pauth_rot(c0, 1);
        unsigned t1 = snx_pauth_rot(c12, 1) ^ snx_pauth_rot(c4, 1) ^ snx_pauth_rot(c0, 2);
        unsigned t2 = snx_pauth_rot(c12, 2) ^ snx_pauth_rot(c8, 1) ^ snx_pauth_rot(c0, 1);
        unsigned t3 = snx_pauth_rot(c12, 1) ^ snx_pauth_rot(c8, 2) ^ snx_pauth_rot(c4, 1);
        out |= (u64)t3 << (4 * i) | (u64)t2 << (4 * (i + 4)) | (u64)t1 << (4 * (i + 8)) | (u64)t0 << (4 * (i + 12));
    }
    return out;
}

/* TweakShuffle and TweakInvShuffle, with the tweak's LFSR on the cells it updates: TweakCellRot is
   b3 = b0 ^ b1, b2..b0 = b3..b1, and TweakCellInvRot undoes it */
static u64 snx_pauth_tweak_shuffle(u64 in) {
    u64 out = 0;
    for (unsigned i = 0; i < 16; ++i) {
        unsigned cell = snx_pauth_cell(in, snx_pauth_tweak[i]);
        if (SNX_PAUTH_TWEAK_ROT >> i & 1) cell = (((cell ^ (cell >> 1)) & 1) << 3) | (cell >> 1);
        out |= (u64)cell << (4 * i);
    }
    return out;
}
static u64 snx_pauth_tweak_inv_shuffle(u64 in) {
    u64 out = 0;
    for (unsigned i = 0; i < 16; ++i) {
        unsigned cell = snx_pauth_cell(in, i);
        if (SNX_PAUTH_TWEAK_ROT >> i & 1) cell = ((cell << 1) & 0xeu) | (((cell >> 3) ^ cell) & 1);
        out |= (u64)cell << (4 * snx_pauth_tweak[i]);
    }
    return out;
}

/* ComputePAC: key_hi is K<127:64> (the whitening key, key0), key_lo K<63:0> (the core key, key1) */
u64 snx_pauth_qarma5_c(u64 data, u64 modifier, u64 key_hi, u64 key_lo) {
    static const u64 rc[5] = {0, 0x13198a2e03707344ull, 0xa4093822299f31d0ull, 0x082efa98ec4e6c89ull,
                              0x452821e638d01377ull};
    const u64 alpha = 0xc0ac29b7c97c50ddull;
    u64 modk0 = (key_hi << 63) | (key_hi >> 2) << 1 | ((key_hi >> 63 ^ key_hi >> 1) & 1);
    u64 tweak = modifier, state = data ^ key_hi;
    for (unsigned i = 0; i < 5; ++i) {
        state ^= key_lo ^ tweak ^ rc[i];
        if (i > 0) state = snx_pauth_mult(snx_pauth_permute(state, snx_pauth_shuffle));
        state = snx_pauth_substitute(state, snx_pauth_sub);
        tweak = snx_pauth_tweak_shuffle(tweak);
    }
    state ^= modk0 ^ tweak;
    state = snx_pauth_mult(snx_pauth_permute(state, snx_pauth_shuffle));
    state = snx_pauth_substitute(state, snx_pauth_sub);
    state = snx_pauth_mult(snx_pauth_permute(state, snx_pauth_shuffle));
    state ^= key_lo;
    state = snx_pauth_permute(state, snx_pauth_inv_shuffle);
    state = snx_pauth_substitute(state, snx_pauth_inv_sub);
    state = snx_pauth_permute(snx_pauth_mult(state), snx_pauth_inv_shuffle);
    state ^= key_hi ^ tweak;
    for (unsigned i = 0; i < 5; ++i) {
        state = snx_pauth_substitute(state, snx_pauth_inv_sub);
        if (i < 4) state = snx_pauth_permute(snx_pauth_mult(state), snx_pauth_inv_shuffle);
        tweak = snx_pauth_tweak_inv_shuffle(tweak);
        state ^= key_lo ^ tweak ^ rc[4 - i] ^ alpha;
    }
    return state ^ modk0;
}

/* PACGA Xd, Xn, Xm|SP: the upper half of ComputePAC(Xn, Xm, APGAKey), zero below */
u64 snx_pacga_c(u64 data, u64 modifier) { return snx_pauth_qarma5_c(data, modifier, 0, 0) & 0xffffffff00000000ull; }

/* The pointer's address bits with the PAC field (bits 54..va_bits, and 63..56 without TBI) filled from bit 55,
   which selects the upper or lower address range: the original pointer of Auth, and Strip's result */
static u64 snx_pauth_original(u64 ptr, unsigned va_bits, unsigned tbi) {
    u64 field = (tbi ? 0x00ffffffffffffffull : ~0ull) & ~((1ull << va_bits) - 1);
    return ptr >> 55 & 1 ? ptr | field : ptr & ~field;
}

/* Strip (XPACI, XPACD, XPACLRI) */
u64 snx_pauth_strip_c(u64 ptr, unsigned va_bits, unsigned tbi) { return snx_pauth_original(ptr, va_bits, tbi); }

/* AddPAC (PACIA and the rest) with an enabled key, as FEAT_PAuth without FEAT_PAuth2 places it: the code goes
   into the PAC field around bit 55, and a pointer whose extension bits were not all equal gets a corrupt code
   (bit 62, or 54 with TBI, inverted) so that it fails authentication */
u64 snx_pauth_addpac_c(u64 ptr, u64 modifier, u64 key_hi, u64 key_lo, unsigned va_bits, unsigned tbi) {
    u64 original = snx_pauth_original(ptr, va_bits, tbi);
    u64 pac = snx_pauth_qarma5_c(original, modifier, key_hi, key_lo);
    unsigned top = tbi ? 55 : 63;
    u64 extension = (top == 63 ? ~0ull : (1ull << (top + 1)) - 1) & ~((1ull << va_bits) - 1);
    if ((ptr & extension) != 0 && (ptr & extension) != extension) pac ^= 1ull << (top - 1);
    u64 field = extension & ~(1ull << 55);
    return (ptr & ~field) | (pac & field);
}

/* Auth (AUTIA and the rest): the original pointer when the code matches, else that pointer with the error code
   key_b:!key_b in bits 54..53 (62..61 without TBI), which makes it non-canonical */
u64 snx_pauth_auth_c(u64 ptr, u64 modifier, u64 key_hi, u64 key_lo, unsigned va_bits, unsigned tbi, unsigned key_b) {
    u64 original = snx_pauth_original(ptr, va_bits, tbi);
    if (snx_pauth_addpac_c(original, modifier, key_hi, key_lo, va_bits, tbi) == ptr) return original;
    unsigned shift = tbi ? 53 : 61;
    return (original & ~(3ull << shift)) | (u64)(key_b ? 2 : 1) << shift;
}

#endif
