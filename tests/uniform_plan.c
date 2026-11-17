/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "nx/gpu/draw_snapshot.h"
#include "nx/gpu/vk/uniform_plan.h"
int main(void) {
    VkUniformPlan p = {0}, saved;
    assert(vk_uniform_plan_add(&p, 0x10200, 272, 256));
    assert(vk_uniform_plan_add(&p, 0x10000, 272, 256));
    assert(p.count == 2);
    assert(vk_uniform_plan_add(&p, 0x10100, 272, 256));
    assert(p.count == 1 && p.span[0].address == 0x10000 && p.span[0].size == 784 && p.bytes == 1024);
    assert(vk_uniform_plan_add(&p, 0x10000, 16, 256) && p.count == 1);
    saved = p;
    assert(!vk_uniform_plan_add(&p, 0x10001, 16, 256));
    assert(!vk_uniform_plan_add(&p, ~(u64)255, 512, 256));
    assert(!vk_uniform_plan_add(&p, 0x20000, VK_UNIFORM_BYTES, 256));
    assert(!memcmp(&p, &saved, sizeof p));
    memset(&p, 0, sizeof p);
    for (u32 i = 0; i < VK_UNIFORM_SPANS; i++) assert(vk_uniform_plan_add(&p, 0x10000 + 4096ull * i, 16, 256));
    assert(!vk_uniform_plan_add(&p, 0x200000, 16, 256));
    DsState *src = calloc(1, sizeof *src), *out = calloc(1, sizeof *out);
    assert(src && out);
    src->owner = 0x80000001;
    for (u32 i = 0; i < DS_GENS; i++) src->gen[i] = 1;
    src->bind.cb_addr[0][2] = 0x10000;
    src->inl.bank0[0][12] = 5; src->inl.bank2[4][24] = 7;
    assert(ds_snapshot(out, src, (1u << 0) | (1u << 4), 1));
    assert(!ds_snapshot(out, src, (1u << 0) | (1u << 4), 0));
    src->bind.cb_addr[0][2] = 0x20000; src->gen[DS_BIND]++;
    assert(ds_snapshot(out, src, (1u << 0) | (1u << 4), 0) == sizeof src->bind);
    src->inl.bank0[0][12] = 9; src->inline_gen.bank[0][0] = 3;
    assert(out->inl.bank0[0][12] == 5);
    assert(ds_snapshot(out, src, (1u << 0) | (1u << 4), 0) == DS_INLINE_BANK0);
    assert(out->inl.bank0[0][12] == 9 && out->inl.bank2[4][24] == 7);
    /* A previously omitted stage must still copy a fallback-generation bank. */
    src->inl.bank0[1][12] = 11;
    src->gen[DS_INLINE] = 4;
    ds_snapshot(out, src, 1u << 0, 0);
    ds_snapshot(out, src, 1u << 1, 0);
    assert(out->inl.bank0[1][12] == 11);
    src->owner++; src->inl.bank0[1][12] = 13;
    ds_snapshot(out, src, 1u << 1, 0);
    assert(out->inl.bank0[1][12] == 13);
    free(src); free(out);
    return 0;
}
