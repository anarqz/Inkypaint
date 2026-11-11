/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/platform/log.h"
#include "nx/gpu/texture/blocklinear.h"
#include <string.h>

typedef struct {
    u32 bl, pitch, wb, h, z, bh, bd, ox, oy;
} CopySide;
typedef struct {
    CopySide src, dst;
    u32 line, lines, cs, ns, nd, remap, fill, sel[4], a, b, switch2;
} CopyParams;
static u64 span(const GpuDmaSide* s, u32 lines, u32 line) {
    if (!s->bl) return (u64)s->pitch * (lines - 1) + line;
    return bl_gobs_x(s->wb) * bl_block_rows(s->h, s->bh) * bl_block_size(s->bh, s->bd) * ((s->z >> s->bd) + 1);
}
static CopySide side(const GpuDmaSide* s) {
    return (CopySide){s->bl, s->pitch, s->wb, s->h, s->z, s->bh, s->bd, s->ox, s->oy};
}
static void flush_over(u64 a, u64 n) {
    for (u32 i = 0; i < MTL_SURFACES; i++) {
        MtSurface* s = &g_mtl.surfaces[i];
        if (s->texture && !s->cpu && s->dirty && a < s->address + s->size && s->address < a + n) {
            MT_NOTE("dma");
            mt_surface_flush(s);
        }
    }
}
int mt_dma(const GpuDmaOp* o) {
    if (!o->width || !o->lines) return 1;
    MT_TRACE("dma %llx -> %llx, %u x %u\n", (unsigned long long)o->src.addr, (unsigned long long)o->dst.addr,
             o->line_out, o->lines);
    mt_land();
    mt_end();
    mt_submit(0);
    u64 sn = o->fill ? 16 : span(&o->src, o->lines, o->line_in), dn = span(&o->dst, o->lines, o->line_out);
    if (sn + dn > MTL_BATCH_BYTES / 2)
        fatal("Metal DMA needs chunking (%llu source, %llu destination bytes)", (unsigned long long)sn,
              (unsigned long long)dn);
    flush_over(o->src.addr, sn);
    flush_over(o->dst.addr, dn);
    MtBuffer src = mt_upload(sn, 256), dst = mt_guest(o->dst.addr, dn);
    if (o->fill)
        memset(src.bytes, 0, sn);
    else if (o->snap)
        memcpy(src.bytes, o->snap, sn);
    else
        gmem_read(o->src.addr, src.bytes, sn);
    CopyParams p = {.src = side(&o->src),
                    .dst = side(&o->dst),
                    .line = o->line_out,
                    .lines = o->lines,
                    .cs = o->cs,
                    .ns = o->ns,
                    .nd = o->nd,
                    .remap = o->remap && (o->fill || o->shuffle),
                    .fill = o->fill,
                    .a = o->const_a,
                    .b = o->const_b,
                    .switch2 = g_gob_native};
    memcpy(p.sel, o->sel, sizeof p.sel);
    static id<MTLComputePipelineState> pipe;
    if (!pipe) {
        NSError* error = nil;
        id<MTLFunction> f = [g_mtl.utility newFunctionWithName:@"dma_copy"];
        pipe = [g_mtl.device newComputePipelineStateWithFunction:f error:&error];
        [f release];
        if (!pipe) fatal("Metal DMA pipeline: %s", error.localizedDescription.UTF8String);
    }
    [dst.buffer retain];
    id<MTLComputeCommandEncoder> e = [mt_command() computeCommandEncoder];
    e.label = @"Inkypaint DMA";
    [e setComputePipelineState:pipe];
    [e setBuffer:src.buffer offset:src.offset atIndex:0];
    [e setBuffer:dst.buffer offset:dst.offset atIndex:1];
    [e setBytes:&p length:sizeof p atIndex:2];
    [e dispatchThreads:MTLSizeMake(o->line_out, o->lines, 1) threadsPerThreadgroup:MTLSizeMake(32, 4, 1)];
    [e endEncoding];
    mt_why(MT_WHY_DMA);
    mt_finish();
    gmem_write(o->dst.addr, dst.bytes, dn);
    [dst.buffer release];
    for (u32 i = 0; i < MTL_SURFACES; i++) {
        MtSurface* s = &g_mtl.surfaces[i];
        if (s->texture && !s->cpu && o->dst.addr < s->address + s->size && s->address < o->dst.addr + dn) {
            MT_NOTE("dma wrote");
            mt_surface_upload(s, NULL);
        }
    }
    return 1;
}

MtBuffer mt_indices(MtBuffer source, u32 count, u32 bytes, int restart, u32 restart_index) {
    mt_end();
    MtBuffer dest = mt_upload((u64)count * 4, 256);
    static id<MTLComputePipelineState> pipe;
    if (!pipe) {
        NSError* error = nil;
        id<MTLFunction> f = [g_mtl.utility newFunctionWithName:@"index_convert"];
        pipe = [g_mtl.device newComputePipelineStateWithFunction:f error:&error];
        [f release];
        if (!pipe) fatal("Metal index conversion pipeline: %s", error.localizedDescription.UTF8String);
    }
    u32 params[] = {count, bytes, !!restart, restart_index};
    id<MTLComputeCommandEncoder> e = [mt_command() computeCommandEncoder];
    e.label = @"Inkypaint index conversion";
    [e setComputePipelineState:pipe];
    [e setBuffer:source.buffer offset:source.offset atIndex:0];
    [e setBuffer:dest.buffer offset:dest.offset atIndex:1];
    [e setBytes:params length:sizeof params atIndex:2];
    [e dispatchThreads:MTLSizeMake(count, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [e endEncoding];
    return dest;
}
