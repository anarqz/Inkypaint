/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_DRAW_SNAPSHOT_H
#define SNX_DRAW_SNAPSHOT_H
#include <string.h>
#include "nx/gpu/draw_state.h"
/* A bounded queue owns its state. Unchanged groups stay in the destination;
   inline generations are normalized so a later stage-mask change is safe. */
static inline u64 ds_snapshot(DsState* dst, const DsState* src, u32 stages, int fresh) {
    u64 bytes = 0;
    int all = fresh || dst->owner != src->owner;
#define SNAP(group, field) do { \
    if (all || dst->gen[group] != src->gen[group]) { \
        memcpy(&dst->field, &src->field, sizeof dst->field); bytes += sizeof dst->field; \
    } \
} while (0)
    SNAP(DS_PROGRAMS, prog); SNAP(DS_VFORMAT, vfmt); SNAP(DS_BLEND, blend);
    SNAP(DS_RASTER_KEY, rkey); SNAP(DS_XFB, xfb); SNAP(DS_TARGETS, tgt);
    SNAP(DS_DYNAMIC, dyn); SNAP(DS_VIEWPORTS, vp); SNAP(DS_VBUF, vbuf);
    SNAP(DS_INDEX, index); SNAP(DS_BIND, bind);
#undef SNAP
    for (u32 s = 0; s < DS_GFX_STAGES; s++) if (all || (stages >> s & 1))
        for (u32 b = 0; b < 2; b++) {
            u64 gen = src->inline_gen.bank[s][b] ? src->inline_gen.bank[s][b] : src->gen[DS_INLINE];
            if (all || dst->inline_gen.bank[s][b] != gen) {
                u8* out = b ? dst->inl.bank2[s] : dst->inl.bank0[s];
                const u8* in = b ? src->inl.bank2[s] : src->inl.bank0[s];
                u32 n = b ? DS_INLINE_BANK2 : DS_INLINE_BANK0;
                memcpy(out, in, n); bytes += n;
                dst->inline_gen.bank[s][b] = gen;
            }
        }
    u64 root = src->inline_gen.root ? src->inline_gen.root : src->gen[DS_INLINE];
    if (all || dst->inline_gen.root != root) {
        memcpy(dst->inl.root, src->inl.root, sizeof dst->inl.root);
        bytes += sizeof dst->inl.root; dst->inline_gen.root = root;
    }
    dst->owner = src->owner;
    memcpy(dst->gen, src->gen, sizeof dst->gen);
    return bytes;
}
#endif
