/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/platform/log.h"
#include "nx/gpu/texture/blocklinear.h"
#include <string.h>
#include <stdlib.h>
#include "nx/memory/mem.h"
#include "nx/hle/services/nvdrv.h"
#include <xxhash.h>

/* Texture downloads use GPU-private intermediate buffers, separate from live vertex/index/argument pages.
   Each band waits before reuse; only the final block-linear output is copied into host-cached memory. */
static id<MTLBuffer> readback_scratch[3];
static MtBuffer readback_buffer(u64 size, u32 slot) {
    if (!size || size > MTL_BATCH_BYTES) fatal("Metal readback scratch exceeds its bounded band");
    if (!readback_scratch[slot] || readback_scratch[slot].length < size) {
        [readback_scratch[slot] release];
        readback_scratch[slot] = [g_mtl.device newBufferWithLength:size options:MTLResourceStorageModePrivate];
        if (!readback_scratch[slot]) fatal("Metal readback scratch allocation failed");
        readback_scratch[slot].label = @"Inkypaint private readback scratch";
    }
    return (MtBuffer){readback_scratch[slot], 0, NULL};
}
void mt_layout_region(MtBuffer src, MtBuffer dst, u32 wb, u32 h, u32 d, u32 pitch, u32 bh, u32 bd, int linear,
                      int to_block, u32 y0, u32 rows, u32 z0, u32 bias) {
    mt_end();
    u32 params[] = {wb, h,    d,  pitch, bh, bd, linear == 1 ? wb : (u32)linear, (u32)to_block, (u32)g_gob_native,
                    y0, rows, z0, bias};
    id<MTLComputeCommandEncoder> e = [mt_command() computeCommandEncoder];
    e.label = @"Inkypaint surface layout";
    [e setComputePipelineState:g_mtl.layout];
    [e setBuffer:src.buffer offset:src.offset atIndex:0];
    [e setBuffer:dst.buffer offset:dst.offset atIndex:1];
    [e setBytes:params length:sizeof params atIndex:2];
    [e dispatchThreads:MTLSizeMake(wb, rows, d) threadsPerThreadgroup:MTLSizeMake(32, 4, 1)];
    [e endEncoding];
}
void mt_layout(MtBuffer src, MtBuffer dst, u32 wb, u32 h, u32 d, u32 pitch, u32 bh, u32 bd, int linear, int to_block) {
    mt_layout_region(src, dst, wb, h, d, pitch, bh, bd, linear, to_block, 0, h, 0, 0);
}
static u32 maximum(u32 a, u32 b) { return a > b ? a : b; }
/* TIC component selectors describe memory bytes. BGRA targets expose those same bytes through the
   swizzled view below; sRGB is a view interpretation, not a different backing allocation. */
static int target_format_matches(MTLPixelFormat target, MTLPixelFormat sampled) {
    if (target == sampled) return 1;
    int target_rgba = target == MTLPixelFormatRGBA8Unorm || target == MTLPixelFormatRGBA8Unorm_sRGB;
    int target_bgra = target == MTLPixelFormatBGRA8Unorm || target == MTLPixelFormatBGRA8Unorm_sRGB;
    int sampled_rgba = sampled == MTLPixelFormatRGBA8Unorm || sampled == MTLPixelFormatRGBA8Unorm_sRGB;
    return (target_rgba || target_bgra) && sampled_rgba;
}
static u32 level_bh(u32 height, u32 block_h, u32 level) {
    u32 h = maximum(height >> level, 1);
    while (block_h && h <= (4u << block_h)) block_h--;
    return block_h;
}
static u64 level_size(const MtSurface* s, u32 level, u32* pitch, u32* bh, u32* bd) {
    u32 wb = ((maximum(s->width >> level, 1) + s->format.bw - 1) / s->format.bw) * s->format.bpp;
    u32 h = (maximum(s->height >> level, 1) + s->format.bh - 1) / s->format.bh;
    u32 d = maximum(s->depth >> level, 1);
    *pitch = (wb + 255) & ~255u;
    *bh = s->target ? s->bh : level_bh(h, s->bh, 0);
    *bd = s->bd;
    if (!s->target)
        for (u32 l = 1; l <= level; l++) {
            u32 ld = maximum(s->depth >> l, 1);
            if (*bd && ld <= (1u << (*bd - 1))) (*bd)--;
        }
    if (s->layout)
        return bl_gobs_x(wb) * bl_block_rows(h, *bh) * bl_block_size(*bh, *bd) * ((d + (1u << *bd) - 1) >> *bd);
    return (u64)s->pitch * h * d;
}
/* Surfaces by address: most lookups name one, and a scan of the whole table for each was a third of a draw. */
static u32 bucket(u64 address) { return (u32)(((address >> 12) * 0x9E3779B97F4A7C15ull) >> 32) % MTL_SURFACES; }
static MtSurface* chain_first(u64 address) {
    u16 i = g_mtl.chains[bucket(address)];
    return i ? &g_mtl.surfaces[i - 1] : NULL;
}
static MtSurface* chain_next(const MtSurface* s) { return s->chain ? &g_mtl.surfaces[s->chain - 1] : NULL; }
static void chain_add(MtSurface* s) {
    u32 b = bucket(s->address);
    s->chain = g_mtl.chains[b];
    g_mtl.chains[b] = (u16)(s - g_mtl.surfaces + 1);
}
static void chain_remove(MtSurface* s) {
    u16* link = &g_mtl.chains[bucket(s->address)];
    u16 self = (u16)(s - g_mtl.surfaces + 1);
    while (*link && *link != self) link = &g_mtl.surfaces[*link - 1].chain;
    if (*link) *link = s->chain;
}
static void evict(MtSurface* s) {
    /* Dirty targets must survive eviction. Landing them is deliberately explicit and ordered. */
    const char* why = g_mtl.note;
    if (s->dirty) {
        MT_NOTE("evict");
        mt_surface_flush(s);
    }
    g_mtl.note = why;
    if (mt_in_pass(s)) mt_end();
    if (g_mtl.last == s) g_mtl.last = NULL;
    g_mtl.stat.evictions++;
    MT_TRACE("evict %llx %ux%u key %x %s dirty %d (%s)\n", (unsigned long long)s->address, s->width, s->height, s->key,
             s->target ? "target" : s->cpu ? "frame" : "texture", s->dirty, g_mtl.note ? g_mtl.note : "budget");
    g_mtl.note = NULL;
    g_mtl.surface_bytes -= s->texture.allocatedSize;
    if (s->target) g_mtl.target_epoch++;
    chain_remove(s);
    for (u32 i = 0; i < 8; i++) [s->views[i].texture release];
    [s->texture release];
    memset(s, 0, sizeof *s);
}
static int mapping_surface(const MtSurface* s, u64 address, u64 size, int full) {
    if (!s->texture) return 0;
    if (s->cpu)
        return full && size && (s->address <= address ? address - s->address < s->size : s->address - address < size);
    return mt_mapping_overlap(s->address, s->size, address, size, full);
}
void mt_surface_mapping(u64 address, u64 size, int full) {
    int dirty = 0;
    for (u32 i = 0; i < MTL_SURFACES; i++)
        if (g_mtl.surfaces[i].dirty && mapping_surface(&g_mtl.surfaces[i], address, size, full)) {
            dirty = 1;
            break;
        }
    if (dirty) mt_release_drain();
    for (u32 i = 0; i < MTL_SURFACES; i++)
        if (mapping_surface(&g_mtl.surfaces[i], address, size, full)) evict(&g_mtl.surfaces[i]);
}
static MtSurface* allocate(MtSurface desc, MTLTextureType type) {
    if (!desc.format.pixel || !desc.width || !desc.height || desc.width > 16384 || desc.height > 16384)
        fatal("Metal surface format %x or size %ux%u is unsupported", desc.key, desc.width, desc.height);
    if (desc.format.stencil && !desc.zeta) fatal("Metal depth/stencil format %x has no packing mode", desc.key);
    MTLTextureDescriptor* td = [[MTLTextureDescriptor alloc] init];
    td.textureType = type;
    td.pixelFormat = desc.format.pixel;
    td.width = desc.width;
    td.height = desc.height;
    td.depth = desc.depth;
    td.arrayLength = type == MTLTextureTypeCube ? 1 : type == MTLTextureTypeCubeArray ? desc.layers / 6 : desc.layers;
    td.mipmapLevelCount = desc.levels;
    td.storageMode = MTLStorageModePrivate;
    td.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
    if (desc.target) td.usage |= MTLTextureUsageRenderTarget;
    id<MTLTexture> image = [g_mtl.device newTextureWithDescriptor:td];
    [td release];
    if (!image) fatal("Metal could not allocate surface %x (%ux%u)", desc.key, desc.width, desc.height);
    image.label = desc.target ? @"Inkypaint render target" : @"Inkypaint texture";
    u64 bytes = image.allocatedSize;
    if (bytes > g_mtl.budget) {
        [image release];
        fatal("Metal surface exceeds the surface cache budget");
    }
    MtSurface* slot = NULL;
    while (g_mtl.surface_bytes + bytes > g_mtl.budget) {
        MtSurface* oldest = NULL;
        for (u32 i = 0; i < MTL_SURFACES; i++) {
            MtSurface* s = &g_mtl.surfaces[i];
            if (s->texture && s != g_mtl.last && s->pin != g_mtl.bind_epoch && !mt_in_pass(s) &&
                (!oldest || s->used < oldest->used))
                oldest = s;
        }
        if (!oldest) {
            [image release];
            fatal("Metal surface cache is full");
        }
        evict(oldest);
    }
    for (u32 i = 0; i < MTL_SURFACES; i++) {
        MtSurface* s = &g_mtl.surfaces[i];
        if (!s->texture) {
            slot = s;
            break;
        }
        if (s != g_mtl.last && s->pin != g_mtl.bind_epoch && !mt_in_pass(s) && (!slot || s->used < slot->used))
            slot = s;
    }
    if (!slot) fatal("Metal surface table is full");
    if (slot->texture) evict(slot);
    *slot = desc;
    slot->texture = image;
    slot->type = (u32)type;
    chain_add(slot);
    if (slot->target) g_mtl.target_epoch++;
    slot->used = ++g_mtl.serial;
    slot->pin = g_mtl.bind_epoch;
    g_mtl.stat.allocations++;
    MT_TRACE("allocate %llx %ux%ux%u layers %u levels %u key %x %s, %llu KiB (cache %llu MiB)\n",
             (unsigned long long)desc.address, desc.width, desc.height, desc.depth, desc.layers, desc.levels, desc.key,
             desc.target ? "target" : desc.cpu ? "frame" : "texture", (unsigned long long)(bytes >> 10),
             (unsigned long long)(g_mtl.surface_bytes >> 20));
    g_mtl.surface_bytes += bytes;
    for (u32 level = 0; level < slot->levels; level++) {
        u32 p, bh, bd;
        slot->size += level_size(slot, level, &p, &bh, &bd);
    }
    if (slot->layout && !slot->target) {
        u32 pitch, bh, bd;
        level_size(slot, 0, &pitch, &bh, &bd);
        while (bd && slot->depth <= (1u << (bd - 1))) bd--;
        u64 alignment = 512ull << (bh + bd);
        slot->size = (slot->size + alignment - 1) / alignment * alignment;
    }
    slot->size *= slot->layers;
    return slot;
}
MtSurface* mt_surface_find(u64 address, int cpu) {
    /* Targets of several shapes can share an address. The one drawn to last holds what the game means. */
    MtSurface* found = NULL;
    for (u32 i = 0; i < MTL_SURFACES; i++) {
        MtSurface* s = &g_mtl.surfaces[i];
        if (!s->texture) continue;
        if (!cpu && s->cpu) continue;
        u8* host = !s->cpu ? gmem_host(s->address, 1) : NULL;
        u64 a = cpu ? (s->cpu ? s->address : host ? (u64)(host - g_mem) : ~0ull) : s->address;
        if (a == address && (!found || s->revision > found->revision)) found = s;
    }
    if (found) {
        found->used = ++g_mtl.serial;
        found->pin = g_mtl.bind_epoch;
    }
    return found;
}
/* Change checks. All of a surface's memory is hashed until the surface proves stable. Then the check takes
   64 bytes of each 4 KiB, and all of the memory again once in MT_FULL_FRAMES frames. A target's memory is always
   sampled: the game's own writes seldom land in a surface it draws to, and the GPU's are known. */
#define MT_SAMPLE_MIN   (32u << 10)
#define MT_STABLE       8
#define MT_FULL_FRAMES  60
/* The memory is hashed where it is, run by run of the guest mapping. Unmapped pages count by their size. */
static u64 hash_all(MtSurface* s) {
    if (s->cpu) return XXH3_64bits(GP(s->address), s->size);
    u8* host = gmem_host(s->address, s->size);
    if (host) return XXH3_64bits(host, s->size);
    static XXH3_state_t* state;
    if (!state) state = XXH3_createState();
    if (!state) fatal("Metal surface hash allocation failed");
    XXH3_64bits_reset(state);
    for (u64 at = 0; at < s->size;) {
        u64 cpu = 0, n = gmmu_run(s->address + at, s->size - at, &cpu);
        if (n)
            XXH3_64bits_update(state, GP(cpu), n);
        else {
            n = 4096 - ((s->address + at) & 4095);
            if (n > s->size - at) n = s->size - at;
            XXH3_64bits_update(state, &n, sizeof n);
        }
        at += n;
    }
    return XXH3_64bits_digest(state);
}
static u64 hash_samples(MtSurface* s, int* ok) {
    u64 hash = s->size;
    *ok = !s->cpu;
    if (s->cpu) return 0;
    for (u64 at = 0; at + 64 <= s->size;) {
        u64 cpu = 0, n = gmmu_run(s->address + at, s->size - at, &cpu), to = at + n;
        if (!n) {
            at = ((at + 4096) & ~4095ull);
            hash = XXH3_64bits_withSeed(&at, sizeof at, hash);
            continue;
        }
        for (; at + 64 <= to; at += 4096) hash = XXH3_64bits_withSeed(GP(cpu) + (at - (to - n)), 64, hash);
        if (at < to) at = to; /* the run ended inside a sample: the next run starts a new one */
    }
    return hash;
}
static u64 memory_hash(MtSurface* s) {
    u64 t = plat_ns(), hash = 0;
    int ok = 0;
    if (s->sampled) hash = hash_samples(s, &ok);
    if (!ok) {
        s->sampled = 0;
        hash = hash_all(s);
        s->full_hash = hash;
        s->full_frame = g_mtl.frames;
        g_mtl.stat.hash_bytes += s->size;
    } else
        g_mtl.stat.hash_bytes += s->size / 64;
    g_mtl.stat.hashes++;
    g_mtl.stat.hash_ns += plat_ns() - t;
    return hash;
}
/* The memory as it is now is what the surface holds, or is older than what the GPU drew. */
static void baseline(MtSurface* s) {
    if (s->cpu) return;
    /* The marks are read before the bytes: a write that the hash misses shows at the next check. */
    u64 epoch = __atomic_load_n(&g_mtl.memory_epoch, __ATOMIC_ACQUIRE), generation = gpu_mem_generation();
    s->sampled = !(g_mtl.old & 4) && s->size >= MT_SAMPLE_MIN && (s->target || s->stable >= MT_STABLE);
    s->memory_hash = memory_hash(s);
    s->checked = epoch;
    s->generation = s->seen = generation;
}
static void check_memory(MtSurface* s) {
    u64 epoch = __atomic_load_n(&g_mtl.memory_epoch, __ATOMIC_ACQUIRE), generation = gpu_mem_generation();
    if (s->checked == epoch && s->seen == generation) return;
    int written = gpu_mem_dirty_since(s->generation, s->address, s->size);
    if (s->checked == epoch && !written) {
        s->seen = generation;
        return;
    }
    int changed;
    if (s->sampled && (written || (!s->target && g_mtl.frames - s->full_frame >= MT_FULL_FRAMES))) {
        /* Samples say nothing sure about a write of the GPU's front end, and little about a small CPU write. */
        u64 before = s->full_hash;
        s->sampled = 0;
        changed = s->target || memory_hash(s) != before;
        if (!changed) s->stable = MT_STABLE;
    } else
        changed = memory_hash(s) != s->memory_hash;
    if (changed) {
        MT_NOTE(s->dirty ? "memory changed under a dirty target" : "memory changed");
        s->stable = 0;
        mt_surface_upload(s, NULL);
        return;
    }
    if (s->stable < MT_STABLE) s->stable++;
    s->checked = epoch;
    s->generation = s->seen = generation;
    if (!(g_mtl.old & 4) && !s->sampled && s->size >= MT_SAMPLE_MIN && (s->target || s->stable >= MT_STABLE))
        baseline(s);
}
static void depth_convert(MtBuffer packed, MtBuffer depth, MtBuffer stencil, u32 w, u32 h, u32 pitch, u32 dp, u32 sp,
                          u32 mode, int pack) {
    static id<MTLComputePipelineState> pipe;
    if (!pipe) {
        NSError* error = nil;
        id<MTLFunction> f = [g_mtl.utility newFunctionWithName:@"depth_planes"];
        pipe = [g_mtl.device newComputePipelineStateWithFunction:f error:&error];
        [f release];
        if (!pipe) fatal("Metal depth packing pipeline: %s", error.localizedDescription.UTF8String);
    }
    u32 params[] = {w, h, pitch, dp, sp, mode, (u32)pack};
    id<MTLComputeCommandEncoder> e = [mt_command() computeCommandEncoder];
    e.label = @"Inkypaint depth packing";
    [e setComputePipelineState:pipe];
    [e setBuffer:packed.buffer offset:packed.offset atIndex:0];
    [e setBuffer:depth.buffer offset:depth.offset atIndex:1];
    [e setBuffer:stencil.buffer offset:stencil.offset atIndex:2];
    [e setBytes:params length:sizeof params atIndex:3];
    [e dispatchThreads:MTLSizeMake(w, h, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [e endEncoding];
}
void mt_surface_upload(MtSurface* s, const void* cpu) {
    mt_end();
    s->clear = 0; /* every texel is replaced */
    g_mtl.stat.uploads++;
    g_mtl.stat.upload_bytes += s->size;
    MT_TRACE("upload %llx %ux%u key %x %s, %llu KiB (%s)\n", (unsigned long long)s->address, s->width, s->height, s->key,
             s->target ? "target" : s->cpu ? "frame" : "texture", (unsigned long long)(s->size >> 10),
             g_mtl.note ? g_mtl.note : "new or changed");
    g_mtl.note = NULL;
    u64 layer_stride = s->size / s->layers;
    for (u32 layer = 0; layer < s->layers; layer++) {
        u64 at = layer_stride * layer;
        for (u32 l = 0; l < s->levels; l++) {
            u32 pitch, bh, bd;
            u64 level_bytes = level_size(s, l, &pitch, &bh, &bd);
            u32 w = maximum(s->width >> l, 1), h = maximum(s->height >> l, 1), d = maximum(s->depth >> l, 1);
            u32 rows = (h + s->format.bh - 1) / s->format.bh,
                wb = ((w + s->format.bw - 1) / s->format.bw) * s->format.bpp;
            u32 block_h = s->layout ? 8u << bh : 1;
            u64 block_row = s->layout ? bl_gobs_x(wb) * bl_block_size(bh, bd) : s->pitch;
            u32 band = (u32)((2u << 20) / block_row) * block_h;
            if (!band && block_row <= 8u << 20) band = block_h;
            if (!band)
                fatal("Metal texture block row requires horizontal staging bands (%llu bytes)",
                      (unsigned long long)block_row);
            if (band > rows) band = rows;
            for (u32 z = 0; z < d; z++)
                for (u32 y = 0; y < rows;) {
                    @autoreleasepool {
                        u32 n = rows - y < band ? rows - y : band;
                        u64 lo = s->layout ? (u64)(z >> bd) * bl_block_rows(rows, bh) * block_row +
                                                 (u64)(y >> (3 + bh)) * block_row
                                           : ((u64)z * rows + y) * s->pitch;
                        u64 bytes = s->layout ? bl_block_rows(n, bh) * block_row : (u64)s->pitch * n;
                        MtBuffer raw = mt_upload(bytes, 256);
                        if (cpu)
                            memcpy(raw.bytes, (const u8*)cpu + at + lo, bytes);
                        else
                            gmem_read(s->address + at + lo, raw.bytes, bytes);
                        MtBuffer lin = mt_upload((u64)pitch * n, 256);
                        mt_layout_region(raw, lin, wb, rows, 1, pitch, bh, bd, s->layout ? 0 : s->pitch, 0, y, n, z,
                                         (u32)lo);
                        u32 pixel_y = y * s->format.bh, pixel_h = n * s->format.bh;
                        if (pixel_h > h - pixel_y) pixel_h = h - pixel_y;
                        MtBuffer dep = {0}, st = {0};
                        u32 dp = (w * 4 + 255) & ~255u, sp = (w + 255) & ~255u;
                        if (s->format.stencil) {
                            dep = mt_upload((u64)dp * pixel_h, 256);
                            st = mt_upload((u64)sp * pixel_h, 256);
                            depth_convert(lin, dep, st, w, pixel_h, pitch, dp, sp, s->zeta, 0);
                        }
                        id<MTLBlitCommandEncoder> e = [mt_command() blitCommandEncoder];
                        e.label =
                            getenv("MTL_DEBUG_LAYER")
                                ? [NSString
                                      stringWithFormat:@"upload %llx %ux%u fmt %x mip %u slice %u y %u h %u pitch %u",
                                                       (unsigned long long)s->address, w, h, s->key, l, layer, pixel_y,
                                                       pixel_h, pitch]
                                : @"Inkypaint surface upload";
                        if (s->format.stencil) {
                            [e copyFromBuffer:dep.buffer
                                       sourceOffset:dep.offset
                                  sourceBytesPerRow:dp
                                sourceBytesPerImage:(u64)dp * pixel_h
                                         sourceSize:MTLSizeMake(w, pixel_h, 1)
                                          toTexture:s->texture
                                   destinationSlice:layer
                                   destinationLevel:l
                                  destinationOrigin:MTLOriginMake(0, pixel_y, z)
                                            options:MTLBlitOptionDepthFromDepthStencil];
                            [e copyFromBuffer:st.buffer
                                       sourceOffset:st.offset
                                  sourceBytesPerRow:sp
                                sourceBytesPerImage:(u64)sp * pixel_h
                                         sourceSize:MTLSizeMake(w, pixel_h, 1)
                                          toTexture:s->texture
                                   destinationSlice:layer
                                   destinationLevel:l
                                  destinationOrigin:MTLOriginMake(0, pixel_y, z)
                                            options:MTLBlitOptionStencilFromDepthStencil];
                        } else
                            [e copyFromBuffer:lin.buffer
                                       sourceOffset:lin.offset
                                  sourceBytesPerRow:pitch
                                sourceBytesPerImage:(u64)pitch * n
                                         sourceSize:MTLSizeMake(w, pixel_h, 1)
                                          toTexture:s->texture
                                   destinationSlice:layer
                                   destinationLevel:l
                                  destinationOrigin:MTLOriginMake(0, pixel_y, z)];
                        [e endEncoding];
                        /* Keep small mip uploads in the bounded batch. mt_upload submits at 32 MiB;
                           submitting every mip needlessly drains the six-flight queue. */
                        y += n;
                    }
                }
            at += level_bytes;
        }
    }
    baseline(s);
    s->dirty = 0;
    s->revision = ++g_mtl.serial;
    s->alias_hash = 0;
}
MtSurface* mt_clear_target(const DsSurf* ds, int depth, int preserve) {
    if (!ds->gva) return NULL;
    MtFormat f = depth ? mt_depth_format(ds->format) : mt_color_format(ds->format);
    u32 linear = !!(ds->mem & (1u << 12));
    u32 w = linear && !depth && f.bpp ? ds->width / f.bpp : ds->width;
    MtSurface* s = NULL;
    for (MtSurface* candidate = chain_first(ds->gva); candidate; candidate = chain_next(candidate)) {
        if (candidate->texture && candidate->target && candidate->address == ds->gva && candidate->width == w &&
            candidate->height == ds->height && candidate->format.pixel == f.pixel && candidate->layout==!linear &&
            candidate->bh==(ds->mem>>4&7)&&candidate->bd==(ds->mem>>8&7)&&candidate->pitch==(linear?ds->width:0)) {
            s = candidate;
            s->used = ++g_mtl.serial;
            s->pin = g_mtl.bind_epoch;
            break;
        }
    }
    if (s && s->target && s->width == w && s->height == ds->height && s->format.pixel == f.pixel) {
        if (preserve)
            check_memory(s);
        else if (s->checked != __atomic_load_n(&g_mtl.memory_epoch, __ATOMIC_ACQUIRE) ||
                 gpu_mem_dirty_since(s->generation, s->address, s->size))
            baseline(s);
        return s;
    }
    /* A game can keep targets of several shapes over one address (scratch targets of a blur chain). Each keeps its
       own surface: replacing one with the other cost a readback and an upload at every switch. */
    if (g_mtl.old & 2)
        for (u32 i = 0; i < MTL_SURFACES; i++) {
            MtSurface* old = &g_mtl.surfaces[i];
            if (old->texture && old->target && old->address == ds->gva) {
                MT_NOTE("target redefined");
                evict(old);
            }
        }
    if (ds->layers > 1) fatal("Metal layered render target requires layered rendering");
    MtSurface desc = {.address = ds->gva,
                      .width = w,
                      .height = ds->height,
                      .depth = 1,
                      .layers = 1,
                      .levels = 1,
                      .pitch = linear ? ds->width : 0,
                      .bh = ds->mem >> 4 & 7,
                      .bd = ds->mem >> 8 & 7,
                      .layout = !linear,
                      .key = ds->format,
                      .zeta = depth ? ds->format : 0,
                      .format = f,
                      .target = 1};
    s = allocate(desc, MTLTextureType2D);
    if (preserve)
        mt_surface_upload(s, NULL);
    else
        baseline(s);
    return s;
}
MtSurface* mt_target(const DsSurf* ds, int depth) { return mt_clear_target(ds, depth, 1); }
/* A render target can name one face/mip of a larger guest texture. Keep both allocations and copy
   rendered subresources on the GPU; replacing the target would invalidate the draw's attachment pointers. */
static void texture_aliases(MtSurface* image) {
    if (image->target || image->depth != 1) return;
    /* Few textures have a target in their memory. Which do changes only when a target comes or goes. */
    if (image->alias_epoch == g_mtl.target_epoch && !image->aliased) return;
    u64 hash = 1469598103934665603ull;
    int aliased = 0;
    for (u32 i = 0; i < MTL_SURFACES; i++) {
        MtSurface* source = &g_mtl.surfaces[i];
        if (!source->texture || !source->target || source->address < image->address ||
            source->address >= image->address + image->size)
            continue;
        aliased = 1;
        if (source->dirty) hash = (hash ^ source->revision ^ source->address) * 1099511628211ull;
    }
    image->aliased = aliased;
    image->alias_epoch = g_mtl.target_epoch;
    if (image->alias_hash == hash) return;
    id<MTLBlitCommandEncoder> encoder = nil;
    for (u32 layer = 0; layer < image->layers; layer++) {
        u64 address = image->address + (image->size / image->layers) * layer;
        for (u32 level = 0; level < image->levels; level++) {
            u32 pitch, bh, bd;
            u64 bytes = level_size(image, level, &pitch, &bh, &bd);
            for (MtSurface* source = chain_first(address); source; source = chain_next(source)) {
                if (!source->texture || !source->target || !source->dirty || source->address != address ||
                    source->format.pixel != image->format.pixel || source->width != maximum(image->width >> level, 1) ||
                    source->height != maximum(image->height >> level, 1))
                    continue;
                source->pin = g_mtl.bind_epoch;
                if (source->clear) {
                    if (encoder) [encoder endEncoding];
                    encoder = nil;
                    mt_surface_settle(source);
                }
                if (!encoder) {
                    mt_end();
                    encoder = [mt_command() blitCommandEncoder];
                    encoder.label = @"Inkypaint target alias copy";
                }
                [encoder copyFromTexture:source->texture
                             sourceSlice:0
                             sourceLevel:0
                            sourceOrigin:MTLOriginMake(0, 0, 0)
                              sourceSize:MTLSizeMake(source->width, source->height, 1)
                               toTexture:image->texture
                        destinationSlice:layer
                        destinationLevel:level
                       destinationOrigin:MTLOriginMake(0, 0, 0)];
            }
            address += bytes;
        }
    }
    if (encoder) [encoder endEncoding];
    image->alias_hash = hash;
}
MtSurface* mt_texture(const u32 tic[8]) {
    TicFields tf;
    tic_decode(tic, &tf);
    MtSurface* s = NULL;
    if (tf.msaa || tf.tile_w) fatal("Metal TIC multisampling or sparse tiles not implemented");
    MtSurface desc = {.address = tf.address,
                      .width = tf.width,
                      .height = tf.height,
                      .depth = 1,
                      .layers = 1,
                      .levels = tf.levels,
                      .pitch = tf.pitch,
                      .bh = tf.block_h,
                      .bd = tf.block_d,
                      .layout = tf.header == 3 || tf.header == 4,
                      .key = tf.format,
                      .format = mt_texture_format(tf.format, tf.srgb)};
    MTLTextureType type = MTLTextureType2D;
    switch (tf.type) {
        case 0: desc.height = 1; break;
        case 1:
        case 7: break;
        case 2:
            type = MTLTextureType3D;
            desc.depth = tf.depth;
            break;
        case 3:
            type = MTLTextureTypeCube;
            desc.layers = 6;
            break;
        case 4: desc.height = 1; /* fall through */
        case 5:
            type = MTLTextureType2DArray;
            desc.layers = tf.depth;
            break;
        case 8:
            type = MTLTextureTypeCubeArray;
            desc.layers = tf.depth * 6;
            break;
        case 6:
            desc.width = tf.buffer_width;
            desc.height = 1;
            desc.levels = 1;
            desc.pitch = desc.width * desc.format.bpp;
            break;
        default: fatal("Metal TIC texture type %u is unsupported", tf.type);
    }
    if (desc.format.stencil) {
        u32 key = tf.format & 0x7f;
        desc.zeta = key == 0x30 ? 0x19 : key == 0x2a ? 0x15 : (key == 0x0d || key == 0x2b) ? 0x16 : 0x14;
    }
    if (!desc.layout) desc.levels = 1;
    u32 maxdim = maximum(maximum(desc.width, desc.height), desc.depth), maxlevels = 1;
    while (maxdim >> maxlevels) maxlevels++;
    if (desc.levels > maxlevels) desc.levels = maxlevels;
    for (MtSurface* candidate = chain_first(tf.address); candidate; candidate = chain_next(candidate)) {
        int reuse = candidate->texture && candidate->address == tf.address && !candidate->cpu &&
                    candidate->width == desc.width && candidate->height == desc.height &&
                    candidate->depth == desc.depth && candidate->layers == desc.layers &&
                    candidate->type == (u32)type &&
                    ((candidate->target && desc.levels == 1 &&
                      target_format_matches(candidate->format.pixel, desc.format.pixel)) ||
                     (!candidate->target && candidate->levels == desc.levels &&
                      (candidate->key & 0x7ffff) == (desc.key & 0x7ffff) && candidate->layout == desc.layout &&
                      candidate->bh == desc.bh && candidate->bd == desc.bd && candidate->pitch == desc.pitch));
        if (reuse) {
            s = candidate;
            s->used = ++g_mtl.serial;
            s->pin = g_mtl.bind_epoch;
            break;
        }
    }
    if (s)
        check_memory(s);
    else {
        s = allocate(desc, type);
        mt_surface_upload(s, NULL);
    }
    texture_aliases(s);
    /* The draw samples it: what the open pass drew into it, or a clear it waits for, comes first. */
    if (mt_in_pass(s)) mt_end();
    mt_surface_settle(s);
    return s;
}
id<MTLTexture> mt_texture_view(MtSurface* s, const u32 tic[8], const u32 tsc[8]) {
    /* TIC selectors name memory components. BGRA render targets expose logical R/B in the opposite order. */
    u32 key = tic[0] & 0xfff80000u;
    int srgb = ((tic[4] >> 22) & 1) && ((tsc[0] >> 13) & 1);
    MTLPixelFormat pixel = mt_texture_format(tic[0], srgb).pixel;
    if (!pixel) pixel = s->format.pixel;
    u32 base = tic[7] & 15, last = (tic[7] >> 4) & 15;
    if (base >= s->levels) fatal("Metal TIC base mip %u exceeds its %u levels", base, s->levels);
    if (last < base) last = base;
    if (last >= s->levels) last = s->levels - 1;
    u32 level_key = base | last << 8;
    if (s->format.depth) pixel = s->format.pixel;
    if (s->format.pixel == MTLPixelFormatBGRA8Unorm || s->format.pixel == MTLPixelFormatBGRA8Unorm_sRGB)
        pixel = srgb ? MTLPixelFormatBGRA8Unorm_sRGB : MTLPixelFormatBGRA8Unorm;
    for (u32 i = 0; i < 8; i++)
        if (s->views[i].texture && s->views[i].swizzle == key && s->views[i].pixel == pixel &&
            s->views[i].levels == level_key)
            return s->views[i].texture;
    static const MTLTextureSwizzle selectors[] = {MTLTextureSwizzleZero,  MTLTextureSwizzleZero, MTLTextureSwizzleRed,
                                                  MTLTextureSwizzleGreen, MTLTextureSwizzleBlue, MTLTextureSwizzleAlpha,
                                                  MTLTextureSwizzleOne,   MTLTextureSwizzleOne};
    MTLTextureSwizzle component[4];
    for (u32 i = 0; i < 4; i++) {
        component[i] = selectors[(tic[0] >> (19 + 3 * i)) & 7];
        if (s->format.pixel == MTLPixelFormatBGRA8Unorm || s->format.pixel == MTLPixelFormatBGRA8Unorm_sRGB) {
            if (component[i] == MTLTextureSwizzleRed)
                component[i] = MTLTextureSwizzleBlue;
            else if (component[i] == MTLTextureSwizzleBlue)
                component[i] = MTLTextureSwizzleRed;
        }
    }
    MTLTextureSwizzleChannels swizzle =
        MTLTextureSwizzleChannelsMake(component[0], component[1], component[2], component[3]);
    u32 slices = s->texture.textureType == MTLTextureType3D ? 1 : s->layers;
    id<MTLTexture> view = s->format.depth ? [s->texture newTextureViewWithPixelFormat:pixel
                                                                          textureType:s->texture.textureType
                                                                               levels:NSMakeRange(base, last - base + 1)
                                                                               slices:NSMakeRange(0, slices)]
                                          : [s->texture newTextureViewWithPixelFormat:pixel
                                                                          textureType:s->texture.textureType
                                                                               levels:NSMakeRange(base, last - base + 1)
                                                                               slices:NSMakeRange(0, slices)
                                                                              swizzle:swizzle];
    if (!view) fatal("Metal texture view could not represent TIC %08x", tic[0]);
    u32 slot = s->next_view++ % 8;
    [s->views[slot].texture release];
    s->views[slot].texture = view;
    s->views[slot].swizzle = key;
    s->views[slot].pixel = pixel;
    s->views[slot].levels = level_key;
    /* A later binding can replace a cached view before this draw is encoded. */
    [[view retain] autorelease];
    return view;
}
/* Metal forbids sampling the current depth attachment; color feedback also needs a stable pre-draw image.
   Keep immutable snapshots while their source revision holds. Both the cache and per-submission allocations are bounded. */
#define MT_FEEDBACK_BYTES (64u << 20)
static struct {
    id<MTLTexture> source;
    u64 revision, used;
    MtSurface image;
} feedback[16];
static u64 feedback_bytes;
static void feedback_drop(u32 i) {
    if (feedback[i].image.texture) feedback_bytes -= feedback[i].image.texture.allocatedSize;
    for (u32 j = 0; j < 8; j++) [feedback[i].image.views[j].texture release];
    [feedback[i].image.texture release];
    [feedback[i].source release];
    memset(&feedback[i], 0, sizeof feedback[i]);
}
void mt_feedback_forget(void) {
    for (u32 i = 0; i < 16; i++) feedback_drop(i);
}
id<MTLTexture> mt_sample_view(const DsState* ds, MtSurface* image, const u32 tic[8], const u32 tsc[8]) {
    int attached = 0;
    if (ds && image->target) {
        attached = ds->tgt.depth.gva == image->address;
        for (u32 i = 0; i < ds->tgt.count && i < 8; i++) attached |= ds->tgt.color[i].gva == image->address;
    }
    if (!attached) return mt_texture_view(image, tic, tsc);
    u32 slot = 0;
    for (u32 i = 0; i < 16; i++) {
        if (feedback[i].source == image->texture && feedback[i].revision == image->revision) {
            feedback[i].used = ++g_mtl.serial;
            return mt_texture_view(&feedback[i].image, tic, tsc);
        }
        if (!feedback[i].source || feedback[i].used < feedback[slot].used) slot = i;
    }
    u64 bytes = image->texture.allocatedSize;
    if (bytes > MT_FEEDBACK_BYTES) fatal("Metal framebuffer feedback exceeds its 64 MiB snapshot budget");
    feedback_drop(slot);
    while (feedback_bytes + bytes > MT_FEEDBACK_BYTES) {
        u32 oldest = 16;
        for (u32 i = 0; i < 16; i++)
            if (feedback[i].source && (oldest == 16 || feedback[i].used < feedback[oldest].used)) oldest = i;
        if (oldest == 16) break;
        feedback_drop(oldest);
    }
    mt_surface_settle(image);
    mt_end();
    if (g_mtl.snapshot_batch_bytes + bytes > MTL_BATCH_BYTES) mt_submit(0);
    MTLTextureDescriptor* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:image->format.pixel
                                                                                          width:image->width
                                                                                         height:image->height
                                                                                      mipmapped:NO];
    descriptor.allowGPUOptimizedContents = image->texture.allowGPUOptimizedContents;
    descriptor.storageMode = MTLStorageModePrivate;
    descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView | MTLTextureUsageRenderTarget;
    id<MTLTexture> copy = [g_mtl.device newTextureWithDescriptor:descriptor];
    if (!copy) fatal("Metal framebuffer snapshot allocation failed");
    copy.label = @"Inkypaint framebuffer snapshot";
    id<MTLBlitCommandEncoder> encoder = [mt_command() blitCommandEncoder];
    encoder.label = @"Inkypaint framebuffer snapshot";
    [encoder copyFromTexture:image->texture
                 sourceSlice:0
                 sourceLevel:0
                sourceOrigin:MTLOriginMake(0, 0, 0)
                  sourceSize:MTLSizeMake(image->width, image->height, 1)
                   toTexture:copy
            destinationSlice:0
            destinationLevel:0
           destinationOrigin:MTLOriginMake(0, 0, 0)];
    [encoder endEncoding];
    g_mtl.snapshot_batch_bytes += copy.allocatedSize;
    if (copy.allocatedSize > MTL_BATCH_BYTES) mt_finish();
    feedback[slot].source = [image->texture retain];
    feedback[slot].revision = image->revision;
    feedback[slot].used = ++g_mtl.serial;
    feedback[slot].image = *image;
    memset(feedback[slot].image.views, 0, sizeof feedback[slot].image.views);
    feedback[slot].image.next_view = 0;
    feedback[slot].image.texture = copy;
    feedback_bytes += copy.allocatedSize;
    return mt_texture_view(&feedback[slot].image, tic, tsc);
}
void mt_surface_flush(MtSurface* s) {
    if (!s->dirty) return;
    mt_surface_settle(s);
    mt_end();
    g_mtl.stat.flushes++;
    g_mtl.stat.flush_bytes += s->size;
    MT_TRACE("flush %llx %ux%u key %x, %llu KiB (%s)\n", (unsigned long long)s->address, s->width, s->height, s->key,
             (unsigned long long)(s->size >> 10), g_mtl.note ? g_mtl.note : "?");
    g_mtl.note = NULL;
    u32 pitch, bh, bd;
    level_size(s, 0, &pitch, &bh, &bd);
    u64 block_row = s->layout ? bl_gobs_x(s->width * s->format.bpp) * bl_block_size(bh, bd) : s->pitch;
    u32 block_h = s->layout ? 8u << bh : 1, band = (u32)((2u << 20) / block_row) * block_h;
    if (!band && block_row <= 8u << 20) band = block_h;
    if (!band)
        fatal("Metal target block row requires horizontal staging bands (%llu bytes)", (unsigned long long)block_row);
    for (u32 y = 0; y < s->height;) {
        @autoreleasepool {
            u32 n = s->height - y < band ? s->height - y : band;
            u64 lo = s->layout ? (u64)(y >> (3 + bh)) * block_row : (u64)y * s->pitch;
            u64 bytes = s->layout ? bl_block_rows(n, bh) * block_row : (u64)n * s->pitch;
            MtBuffer lin = readback_buffer((u64)pitch * n, 0), raw = mt_guest(s->address + lo, bytes);
            MtBuffer dep = {0}, st = {0};
            u32 dp = (s->width * 4 + 255) & ~255u, sp = (s->width + 255) & ~255u;
            if (s->format.stencil) {
                dep = readback_buffer((u64)dp * n, 1);
                st = readback_buffer((u64)sp * n, 2);
            }
            id<MTLBlitCommandEncoder> e = [mt_command() blitCommandEncoder];
            e.label = getenv("MTL_DEBUG_LAYER")
                          ? [NSString stringWithFormat:@"readback %llx %ux%u fmt %x y %u h %u pitch %u",
                                                       (unsigned long long)s->address, s->width, s->height, s->key, y,
                                                       n, pitch]
                          : @"Inkypaint surface readback";
            if (s->format.stencil) {
                [e copyFromTexture:s->texture
                                 sourceSlice:0
                                 sourceLevel:0
                                sourceOrigin:MTLOriginMake(0, y, 0)
                                  sourceSize:MTLSizeMake(s->width, n, 1)
                                    toBuffer:dep.buffer
                           destinationOffset:dep.offset
                      destinationBytesPerRow:dp
                    destinationBytesPerImage:(u64)dp * n
                                     options:MTLBlitOptionDepthFromDepthStencil];
                [e copyFromTexture:s->texture
                                 sourceSlice:0
                                 sourceLevel:0
                                sourceOrigin:MTLOriginMake(0, y, 0)
                                  sourceSize:MTLSizeMake(s->width, n, 1)
                                    toBuffer:st.buffer
                           destinationOffset:st.offset
                      destinationBytesPerRow:sp
                    destinationBytesPerImage:(u64)sp * n
                                     options:MTLBlitOptionStencilFromDepthStencil];
            } else
                [e copyFromTexture:s->texture
                                 sourceSlice:0
                                 sourceLevel:0
                                sourceOrigin:MTLOriginMake(0, y, 0)
                                  sourceSize:MTLSizeMake(s->width, n, 1)
                                    toBuffer:lin.buffer
                           destinationOffset:lin.offset
                      destinationBytesPerRow:pitch
                    destinationBytesPerImage:(u64)pitch * n];
            [e endEncoding];
            if (s->format.stencil) depth_convert(lin, dep, st, s->width, n, pitch, dp, sp, s->zeta, 1);
            mt_layout_region(lin, raw, s->width * s->format.bpp, s->height, 1, pitch, bh, bd, s->layout ? 0 : s->pitch,
                             1, y, n, 0, (u32)lo);
            [raw.buffer retain];
            mt_why(MT_WHY_FLUSH);
            mt_finish();
            gmem_write(s->address + lo, raw.bytes, bytes);
            [raw.buffer release];
            y += n;
        }
    }
    baseline(s);
    s->dirty = 0;
    /* Other targets over this memory hold newer pixels than it does, now as before. */
    for (u32 i = 0; i < MTL_SURFACES; i++) {
        MtSurface* o = &g_mtl.surfaces[i];
        if (o != s && o->texture && !o->cpu && o->dirty && o->address < s->address + s->size &&
            s->address < o->address + o->size)
            baseline(o);
    }
}
void mt_surface_attach(MTLRenderPassDescriptor* d, MtSurface* s, u32 index, int depth) {
    if (!depth) {
        MTLRenderPassColorAttachmentDescriptor* c = d.colorAttachments[index];
        c.texture = s->texture;
        c.loadAction = (s->clear & 1) ? MTLLoadActionClear : MTLLoadActionLoad;
        c.storeAction = MTLStoreActionStore;
        c.clearColor = MTLClearColorMake(s->clear_color[0], s->clear_color[1], s->clear_color[2], s->clear_color[3]);
    } else {
        d.depthAttachment.texture = s->texture;
        d.depthAttachment.loadAction = (s->clear & 2) ? MTLLoadActionClear : MTLLoadActionLoad;
        d.depthAttachment.storeAction = MTLStoreActionStore;
        d.depthAttachment.clearDepth = s->clear_depth;
        if (s->format.stencil) {
            d.stencilAttachment.texture = s->texture;
            d.stencilAttachment.loadAction = (s->clear & 4) ? MTLLoadActionClear : MTLLoadActionLoad;
            d.stencilAttachment.storeAction = MTLStoreActionStore;
            d.stencilAttachment.clearStencil = s->clear_stencil;
        }
    }
    s->clear = 0;
}
void mt_surface_settle(MtSurface* s) {
    if (!s->clear) return;
    mt_end();
    g_mtl.stat.settles++;
    MTLRenderPassDescriptor* d = [MTLRenderPassDescriptor renderPassDescriptor];
    mt_surface_attach(d, s, 0, s->zeta != 0);
    [[mt_command() renderCommandEncoderWithDescriptor:d] endEncoding];
}
void mt_surface_forget(void) {
    mt_end();
    for (u32 i = 0; i < 3; i++) {
        [readback_scratch[i] release];
        readback_scratch[i] = nil;
    }
    for (u32 i = 0; i < MTL_SURFACES; i++) {
        for (u32 j = 0; j < 8; j++) [g_mtl.surfaces[i].views[j].texture release];
        [g_mtl.surfaces[i].texture release];
    }
    memset(g_mtl.surfaces, 0, sizeof g_mtl.surfaces);
    memset(g_mtl.chains, 0, sizeof g_mtl.chains);
    g_mtl.target_epoch++;
    g_mtl.surface_bytes = 0;
    g_mtl.last = NULL;
}

MtSurface* mt_frame(u64 cpu, u32 w, u32 h, u32 pitch, u32 layout, u32 bh, u32 format) {
    MtSurface* s = mt_surface_find(cpu, 1);
    if (s && s->target) return s;
    MtFormat f = mt_color_format(format == 5 ? 0xcf : 0xd5);
    if (format != 1 && format != 2 && format != 5) fatal("Metal display pixel format %u needs conversion", format);
    if (!s || s->width != w || s->height != h || s->format.pixel != f.pixel) {
        if (s) evict(s);
        MtSurface desc = {.address = cpu,
                          .width = w,
                          .height = h,
                          .depth = 1,
                          .layers = 1,
                          .levels = 1,
                          .pitch = pitch > w * 4 ? pitch : w * 4,
                          .bh = bh,
                          .layout = layout == 3,
                          .key = format,
                          .format = f,
                          .cpu = 1};
        s = allocate(desc, MTLTextureType2D);
    }
    if (cpu >= AS_SIZE || s->size > AS_SIZE - cpu) fatal("Metal display buffer exceeds guest memory");
    s->key = format;
    mt_surface_upload(s, g_mem + cpu);
    return s;
}

void mt_surface_census(u64 since) {
    u64 bytes[2][2] = {{0}}, count[2][2] = {{0}};
    for (u32 i = 0; i < MTL_SURFACES; i++) {
        MtSurface* s = &g_mtl.surfaces[i];
        if (!s->texture) continue;
        u64 n = s->texture.allocatedSize;
        int live = s->used >= since;
        bytes[!!s->target][live] += n;
        count[!!s->target][live]++;
        if (n >= 4u << 20)
            LOG("mt: census %llx %ux%ux%u layers %u levels %u key %x %s%s%s, %llu KiB\n", (unsigned long long)s->address,
                s->width, s->height, s->depth, s->layers, s->levels, s->key,
                s->target ? "target" : s->cpu ? "frame" : "texture", s->dirty ? " dirty" : "", live ? " live" : "",
                (unsigned long long)(n >> 10));
    }
    LOG("mt: census targets %llu live (%llu MiB), %llu idle (%llu MiB); textures %llu live (%llu MiB), %llu idle "
        "(%llu MiB)\n",
        (unsigned long long)count[1][1], (unsigned long long)(bytes[1][1] >> 20), (unsigned long long)count[1][0],
        (unsigned long long)(bytes[1][0] >> 20), (unsigned long long)count[0][1],
        (unsigned long long)(bytes[0][1] >> 20), (unsigned long long)count[0][0],
        (unsigned long long)(bytes[0][0] >> 20));
}
