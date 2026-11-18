/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The stamps that the texel readback cache compares (nvn_copy.c, docs/TODO-INKYPAINT.md): a readback's copy lands a
   texture's bytes in the game's destination, and the game often asks for the same region again with nothing written
   between. A stamp names the state of the GPU's side of the texture's storage, so that a read whose stamp is still
   the storage's can come from the kept bytes instead of a round trip through the GPU thread. */
#include "nx/gpu/gpu.h"
#include "nx/memory/mem.h"
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/vk/memstamp.h"

int vk_mem_stamp(int watch, u64 gva, u64 cpu, u64 size, RendererMemStamp* s) {
    if (!size || !cpu || watch < 0 || watch >= RENDERER_WATCHES) return 0;
    /* the watch takes the range: a surface written over it after this raises its count */
    vk_watch_set(watch, gva, size);
    s->gpu = gpu_mem_generation();
    s->surf = vk_watch_stamp(watch);
    s->ww = vk_ww_now();
    s->mirror = vk_mirror_write_gen(); /* a program's write through the mirror does not raise any of those */
    return 1;
}

int vk_mem_stamp_same(int watch, u64 gva, u64 cpu, u64 size, const RendererMemStamp* s) {
    int w;
    if (!size || !cpu || watch < 0 || watch >= RENDERER_WATCHES) return 1;
    /* the GPU's pages of the range after the stamp: the counter their write raised is above the stamp's */
    if (gpu_mem_gpu_written_since(s->gpu, gva, size) || gpu_mem_cpu_written_since(s->gpu, cpu, size)) return 1;
    if (vk_watch_stamp(watch) != s->surf) return 2;
    /* a program wrote the mirror: the read's bytes come from the mirror when its pages are pending there
       (buffer.c buf_get), and its pages' GPU stamps do not move until the write lands */
    if (vk_mirror_write_gen() != s->mirror) return 4;
    /* 1 when the CPU wrote the range since the stamp's clock, -1 when the tracking can't tell: then the cache keeps
       nothing, and the reads go through the GPU as before */
    w = vk_written_since(GP(cpu), size, s->ww);
    return w == 0 ? 0 : 3;
}
