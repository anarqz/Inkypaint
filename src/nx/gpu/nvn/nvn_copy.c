/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* nvn's copies. NVN's copies between buffers and textures are the DMA engine's work on the console, and here
   they are the DMA engine's launches (gpu.h GpuDmaOp) that the renderer does on the GPU (vk/dma.c), as
   maxwell/dma.c's are: a texture is a block-linear (or pitch-linear) surface plane at its GPU address, a buffer a
   pitch-linear one. A copy of several slices or layers is a launch for each. The driver copies between textures with
   the 2D engine (its CopyTextureToTexture has no other path), whose blit between render targets the renderer does
   between its images: those copies are that blit when the source is a render target, and a launch when it isn't.

   The CPU's own texel writes (nvnTextureWriteTexels) swizzle into the texture's storage, which is the GPU's work
   (docs/layers/gpu/blocklinear.md): the source's bytes are read as the game calls, and the GPU writes them in order with the
   queues' work */
#include "nx/gpu/nvn/nvn_copy.h"
#include "nx/gpu/nvn/nvn_draw.h"
#include "nx/gpu/gpu.h"
#include "nx/gpu/nvn/nvn_object.h"
#include "nx/gpu/nvn/nvn_state.h"
#include "nx/gpu/nvn/nvn_tex.h"
#include "nx/gpu/nvn/nvn_tic.h"
#include "nx/gpu/draw_state.h"
#include "nx/gpu/renderer.h"
#include "nx/hle/services/nvdrv.h"
#include "nx/memory/own.h"
#include "nx/runtime/platform/plat.h"
#include "nx/runtime/platform/log.h"
#include <stdlib.h>
#include <string.h>

/* A texture's level as a surface plane: the snapshot t, its view v (NULL for none), the level's block dimensions
   (texels a block: bw x bh, bpb bytes), its blocks a row and rows, and which slice a copy's z names */
typedef struct {
    u64 base;  /* the level's first layer */
    u64 layer; /* bytes between layers */
    int bl, volume;
    u32 pitch, wb, columns, rows, depth, bh, bd, bpb;
    int bw, bhp; /* a block's texels */
} TexPlane;
/* A 1D array's public Y coordinate names a layer, not a texel row. Copies use one-row planes internally, as the
   descriptor and texture layout do; region height becomes the number of planes copied. */
static NVNcopyRegion copy_region(const NvnTexture* t, const NVNcopyRegion* region) {
    NVNcopyRegion r = *region;
    if (t->d.target == NVN_TEXTURE_TARGET_1D_ARRAY) {
        r.zoffset = r.yoffset;
        r.depth = r.height;
        r.yoffset = 0;
        r.height = r.height > 0 ? 1 : 0;
    }
    return r;
}
static int tex_plane(const NvnTexture* t, const NvnView* v, TexPlane* p) {
    unsigned level = v && (v->set & NVN_VIEW_LEVELS) ? v->base_level : 0;
    *p = (TexPlane){0};
    if (t->magic != NVN_MAGIC('T', 'E', 'X', 0) || !t->gpu) return 0;
    int bpb = nvn_fmt_bpb((int)(v && (v->set & NVN_VIEW_FORMAT) ? v->format : t->d.format), &p->bw, &p->bhp);
    if (bpb <= 0 || p->bw <= 0 || p->bhp <= 0) return 0;
    NvnTexLayout l;
    nvn_tex_layout(&t->d, &l);
    u32 w = t->d.width >> level ? t->d.width >> level : 1;
    u32 h = t->d.target == NVN_TEXTURE_TARGET_1D_ARRAY ? 1 : (t->d.height >> level ? t->d.height >> level : 1);
    p->bpb = (u32)bpb;
    p->columns = w;
    p->wb = (w + (u32)p->bw - 1) / (u32)p->bw * (u32)bpb;
    p->rows = (h + (u32)p->bhp - 1) / (u32)p->bhp;
    p->layer = l.layer_size;
    p->base = t->gpu + nvn_tex_level_offset(&t->d, level);
    if (v && (v->set & NVN_VIEW_LAYERS)) p->base += (u64)v->min_layer * l.layer_size;
    p->volume = t->d.target == NVN_TEXTURE_TARGET_3D;
    p->depth = p->volume ? (t->d.depth >> level ? t->d.depth >> level : 1) : 1;
    if (t->d.flags & NVN_TEX_LINEAR) {
        p->pitch = t->d.stride ? t->d.stride : p->wb;
        return 1;
    }
    unsigned th, td;
    nvn_tex_level_tiles(&t->d, level, &th, &td);
    p->bl = 1;
    p->bh = th;
    p->bd = td;
    /* a sparse texture's level of rows of whole tiles: the surface is that wide in memory */
    if (l.tile_w) p->wb = nvn_tex_level_gobs(&t->d, level) * 64;
    return 1;
}
/* the plane's side of a copy of the region at texels (x, y) of slice or layer z */
static void tex_side(const TexPlane* p, i32 x, i32 y, i32 z, GpuDmaSide* s) {
    *s = (GpuDmaSide){0};
    s->addr = p->base + (p->volume ? 0 : (u64)z * p->layer);
    s->bl = p->bl;
    s->pitch = p->pitch;
    s->wb = p->wb;
    s->h = p->rows;
    s->z = p->volume ? (u32)z : 0;
    s->bh = p->bh;
    s->bd = p->bd;
    s->ox = (u32)x / (u32)p->bw * p->bpb;
    s->oy = (u32)y / (u32)p->bhp;
}
/* the copy, on the GPU; a render target over the destination takes the new bytes */
static void launch(const GpuDmaOp* o) {
    if (!g_renderer_up || !g_renderer->dma_copy) {
        LOG_LIMIT(4, "nvn: a copy before the renderer started, skipped\n");
        return;
    }
    if (!g_renderer->dma_copy(o)) LOG_LIMIT(4, "nvn: the GPU could not do a copy, skipped\n");
    if (g_renderer->rt_reload) g_renderer->rt_reload(o->dst.addr);
}
/* lines of a region w texels wide and h high on the plane */
static void region_lines(const TexPlane* p, i32 w, i32 h, GpuDmaOp* o) {
    o->multi = 1;
    o->width = ((u32)w + (u32)p->bw - 1) / (u32)p->bw * p->bpb;
    o->lines = ((u32)h + (u32)p->bhp - 1) / (u32)p->bhp;
    o->line_in = o->line_out = o->width;
}

/* A reversed buffer row order cannot be represented by the DMA interface's unsigned pitch. Gather the same
   rectangle on the GPU, once per slice, while preserving the destination's bytes outside the rectangle. */
static void copy_buffer_mirrored(const GpuDmaOp* o, u32 bpb, int to_tex, u32 flags) {
    GpuBlit b = {.src = o->src, .dst = o->dst, .bpp = bpb};
    u32 columns = o->width / bpb;
    if (columns > NVN_BLIT_MAX || o->lines > NVN_BLIT_MAX)
        fatal("nvn: a mirrored buffer copy exceeds %u columns or rows", NVN_BLIT_MAX);
    if (to_tex) {
        b.src.wb = o->width;
        b.src.h = o->lines;
        b.x0 = o->dst.ox / bpb;
        b.y0 = o->dst.oy;
    } else {
        b.dst.wb = o->width;
        b.dst.h = o->lines;
    }
    b.x1 = b.x0 + columns;
    b.y1 = b.y0 + o->lines;
    u32* table = g_nvn.copy.blit;
    u32 sx = to_tex ? 0 : o->src.ox / bpb, sy = to_tex ? 0 : o->src.oy;
    for (u32 i = 0; i < columns; i++) table[i] = sx + (flags & NVN_COPY_FLAGS_MIRROR_X_BIT ? columns - 1 - i : i);
    for (u32 i = 0; i < o->lines; i++)
        table[columns + i] = sy + (flags & NVN_COPY_FLAGS_MIRROR_Y_BIT ? o->lines - 1 - i : i);
    b.src.ox = b.src.oy = b.dst.ox = b.dst.oy = 0;
    b.scol = table;
    b.srow = table + columns;
    if (!g_renderer_up || !g_renderer->blit_mem || !g_renderer->blit_mem(&b))
        LOG_LIMIT(4, "nvn: the GPU could not mirror a buffer/texture copy\n");
    else if (g_renderer->rt_reload)
        g_renderer->rt_reload(b.dst.addr);
}

/* between a buffer at buf and a texture's region, either way (to_tex: the buffer is the source) */
static void copy_buffer_texture(const NvnPCopyB2T* r, const NvnTexture* t, int to_tex, const i64 stride[2],
                                const u8* snap) {
    NVNcopyRegion region = copy_region(t, &r->r);
    i32 depth = region.depth > 0 ? region.depth : 1;
    if (region.width <= 0 || region.height <= 0) return;
    TexPlane p;
    if (!tex_plane(t, r->has_view ? &r->view : NULL, &p)) {
        LOG_LIMIT(4, "nvn: a copy of a texture of format %#x, which the runtime can't lay out\n", t->d.format);
        return;
    }
    GpuDmaOp o = {0};
    region_lines(&p, region.width, region.height, &o);
    u64 row = stride[0] ? (u64)stride[0] : o.width;
    u64 image = stride[1] ? (u64)stride[1] : row * o.lines;
    for (i32 k = 0; k < depth; k++) {
        u64 at = image * (u64)(r->flags & NVN_COPY_FLAGS_MIRROR_Z_BIT ? depth - 1 - k : k);
        GpuDmaSide* b = to_tex ? &o.src : &o.dst;
        tex_side(&p, region.xoffset, region.yoffset, region.zoffset + k, to_tex ? &o.dst : &o.src);
        *b = (GpuDmaSide){0};
        b->addr = r->buffer + at;
        b->pitch = (u32)row;
        o.snap = snap ? snap + at : NULL;
        if (r->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT))
            copy_buffer_mirrored(&o, p.bpb, to_tex, (u32)r->flags);
        else
            launch(&o);
    }
}
/* The 2D engine's format for a depth or stencil texture, by the zeta format of its target: the color format of the
   same bytes that the game's driver gives the engine (NVN 55.15's format table, the word at +0x18 of each entry:
   STENCIL8 R8, DEPTH16 R16, DEPTH24 and DEPTH24_STENCIL8 A8R8G8B8, DEPTH32F R32F, DEPTH32F_STENCIL8 RG32F) */
static u32 depth_2d_format(u32 zeta) {
    switch (zeta) {
        case 0x17: return 0xF3;
        case 0x13: return 0xEE;
        case 0x14: return 0xCF;
        case 0x0A: return 0xE5;
        case 0x19: return 0xCB;
    }
    return 0;
}
/* A texture's slice z as a 2D engine surface (gpu.h Surf2D), the render target the 3D engine would bind there
   (gpu/nvn/nvn_draw.c): its format a target's (a depth texture's the driver's color format of its bytes), its bytes
   a pixel (0 for a depth format), a multisampled texture's size in samples, as the 2D engine sees one. 0 when it
   takes no target */
static int surf2d(u64 snapshot, const NvnView* v, int has_v, i32 z, Surf2D* o, u32* bpp) {
    DsSurf t;
    int depth;
    u32 msaa;
    *o = (Surf2D){0};
    if (!nvn_draw_surface(snapshot, has_v ? v : NULL, &t, &depth, &msaa) || (t.mem >> 16 & 1) || z < 0) return 0;
    *bpp = depth ? 0 : gpu_color_bpp(t.format);
    o->format = depth ? depth_2d_format(t.format) : t.format;
    if (!o->format) return 0;
    o->linear = t.mem >> 12 & 1;
    o->bh = t.mem >> 4 & 15;
    o->depth = 1;
    const NvnTexture* texture = NVN_OBJ(const NvnTexture, snapshot);
    u32 level = has_v && (v->set & NVN_VIEW_LEVELS) ? v->base_level : 0;
    u32 width = texture->d.width >> level ? texture->d.width >> level : 1;
    u32 height = texture->d.target == NVN_TEXTURE_TARGET_1D_ARRAY ? 1
                 : texture->d.height >> level                     ? texture->d.height >> level
                                                                  : 1;
    o->height = height << ds_msaa_log2_y(msaa);
    o->addr = t.gva + (u64)z * t.layer_stride;
    o->width = width << ds_msaa_log2_x(msaa);
    if (o->linear) { /* a pitch-linear target's width is its row pitch in bytes */
        o->pitch = t.width;
    }
    return o->width && o->height;
}
/* a surface as a plane of the GPU's blit from memory: its slice's rows, as fermi2d.c's f2d_plane lays a 2D surface */
static GpuDmaSide blit_plane(const Surf2D* s, u32 bpp) {
    GpuDmaSide p = {0};
    p.addr = s->addr;
    p.bl = !s->linear;
    p.pitch = s->pitch;
    p.wb = s->width * bpp;
    p.h = s->height;
    p.bh = s->bh;
    return p;
}
/* Mirroring Z reverses source slices; destination slices still advance from the destination origin. */
static i32 source_slice(const NvnPCopyT2T* r, i32 k) {
    i32 depth = r->sr.depth > 0 ? r->sr.depth : 1;
    return r->sr.zoffset + (r->flags & NVN_COPY_FLAGS_MIRROR_Z_BIT ? depth - 1 - k : k);
}
/* Formats whose 2D-engine copy converts components. Integer and compressed conversion needs other paths.
   In particular RGB16F/RGB32F have no COPY2D support, despite being valid vertex/texture formats. */
static u32 copy_pixel_format(u32 format) {
    u32 components = 0, index = 0, padding = 0;
    if (format >= NVN_FORMAT_R8 && format <= NVN_FORMAT_RGBA32I) {
        components = (format - NVN_FORMAT_R8) / 12 + 1;
        index = (format - NVN_FORMAT_R8) % 12;
        if (components == 3) return 0;
    } else if (format >= NVN_FORMAT_RGBX8 && format <= NVN_FORMAT_RGBX32I) {
        components = 4;
        index = format - NVN_FORMAT_RGBX8;
        padding = GPU_PIXEL_X;
    }
    if (components) {
        u32 type, bytes;
        switch (index) {
            case 0:
                type = GPU_PIXEL_UNORM;
                bytes = 0;
                break;
            case 1:
                type = GPU_PIXEL_SNORM;
                bytes = 0;
                break;
            case 4:
                type = GPU_PIXEL_FLOAT;
                bytes = 1;
                break;
            case 5:
                type = GPU_PIXEL_UNORM;
                bytes = 1;
                break;
            case 6:
                type = GPU_PIXEL_SNORM;
                bytes = 1;
                break;
            case 9:
                type = GPU_PIXEL_FLOAT;
                bytes = 2;
                break;
            default: return 0;
        }
        return GPU_PIXEL_DESC(bytes, components, type) | padding;
    }
    switch (format) {
        case NVN_FORMAT_RGB5: return GPU_PIXEL_DESC(1, 4, GPU_PIXEL_5551) | GPU_PIXEL_X;
        case NVN_FORMAT_RGB5A1: return GPU_PIXEL_DESC(1, 4, GPU_PIXEL_5551);
        case NVN_FORMAT_RGB565: return GPU_PIXEL_DESC(1, 3, GPU_PIXEL_565);
        case NVN_FORMAT_RGB10A2: return GPU_PIXEL_DESC(2, 4, GPU_PIXEL_1010102);
        case NVN_FORMAT_R11G11B10F: return GPU_PIXEL_DESC(2, 3, GPU_PIXEL_111110);
        case NVN_FORMAT_BGR5: return GPU_PIXEL_DESC(1, 4, GPU_PIXEL_5551) | GPU_PIXEL_BGR | GPU_PIXEL_X;
        case NVN_FORMAT_BGR5A1: return GPU_PIXEL_DESC(1, 4, GPU_PIXEL_5551) | GPU_PIXEL_BGR;
        case NVN_FORMAT_BGR565: return GPU_PIXEL_DESC(1, 3, GPU_PIXEL_565) | GPU_PIXEL_BGR;
        case NVN_FORMAT_BGRX8: return GPU_PIXEL_DESC(0, 4, GPU_PIXEL_UNORM) | GPU_PIXEL_BGR | GPU_PIXEL_X;
        case NVN_FORMAT_BGRA8: return GPU_PIXEL_DESC(0, 4, GPU_PIXEL_UNORM) | GPU_PIXEL_BGR;
        case NVN_FORMAT_RGBA8_SRGB: return GPU_PIXEL_DESC(0, 4, GPU_PIXEL_UNORM) | GPU_PIXEL_SRGB;
        case NVN_FORMAT_RGBX8_SRGB: return GPU_PIXEL_DESC(0, 4, GPU_PIXEL_UNORM) | GPU_PIXEL_SRGB | GPU_PIXEL_X;
        case NVN_FORMAT_BGRA8_SRGB: return GPU_PIXEL_DESC(0, 4, GPU_PIXEL_UNORM) | GPU_PIXEL_SRGB | GPU_PIXEL_BGR;
        case NVN_FORMAT_BGRX8_SRGB:
            return GPU_PIXEL_DESC(0, 4, GPU_PIXEL_UNORM) | GPU_PIXEL_SRGB | GPU_PIXEL_BGR | GPU_PIXEL_X;
    }
    return 0;
}
/* Copies through GPU memory handle volume slices and formats with no render-target representation.
   Only source/destination coordinate tables run on the CPU. The gather converts texels and preserves row padding.
   Linear copies use texel-center coordinates clamped to the actual image bounds, not its padded GOB columns. */
static int copy_memory(const NvnPCopyT2T* r, const TexPlane* source, const TexPlane* destination, u32 source_format,
                       u32 destination_format) {
    u32 conversion = 0;
    int linear = (r->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) != 0;
    if ((linear && (source->volume || destination->volume)) || source->bw != 1 || source->bhp != 1 ||
        destination->bw != 1 || destination->bhp != 1)
        return 0;
    if (source_format != destination_format || linear) {
        u32 sf = copy_pixel_format(source_format), df = copy_pixel_format(destination_format);
        if (!sf || !df) return 0;
        conversion = GPU_BLIT_CONVERT(sf, df) | (linear ? GPU_BLIT_LINEAR_BIT : 0);
    } else if (source->bpb != destination->bpb)
        return 0;
    if (r->sr.width <= 0 || r->sr.height <= 0 || r->dr.width <= 0 || r->dr.height <= 0 || r->sr.xoffset < 0 ||
        r->sr.yoffset < 0 || r->dr.xoffset < 0 || r->dr.yoffset < 0)
        return 1;
    u32 columns = (u32)r->dr.width, rows = (u32)r->dr.height;
    if (columns > NVN_BLIT_MAX || rows > NVN_BLIT_MAX)
        fatal("nvn: a volume copy exceeds %u columns or rows", NVN_BLIT_MAX);
    u32* table = g_nvn.copy.blit;
    for (u32 i = 0; i < columns; i++) {
        double position = ((double)i + 0.5) * r->sr.width / columns;
        double x = r->sr.xoffset + (r->flags & NVN_COPY_FLAGS_MIRROR_X_BIT ? r->sr.width - position : position);
        if (linear) {
            x -= 0.5;
            float at = x <= 0 ? 0 : x >= source->columns ? (float)(source->columns - 1) : (float)x;
            if (at > (float)(source->columns - 1)) at = (float)(source->columns - 1);
            memcpy(table + i, &at, sizeof at);
        } else
            table[i] = (u32)x;
    }
    for (u32 i = 0; i < rows; i++) {
        double position = ((double)i + 0.5) * r->sr.height / rows;
        double y = r->sr.yoffset + (r->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT ? r->sr.height - position : position);
        if (linear) {
            y -= 0.5;
            float at = y <= 0 ? 0 : y >= source->rows ? (float)(source->rows - 1) : (float)y;
            if (at > (float)(source->rows - 1)) at = (float)(source->rows - 1);
            memcpy(table + columns + i, &at, sizeof at);
        } else
            table[columns + i] = (u32)y;
    }
    i32 depth = r->sr.depth > 0 ? r->sr.depth : 1;
    for (i32 k = 0; k < depth; k++) {
        GpuBlit b = {.bpp = source->bpb,
                     .fmt = conversion,
                     .x0 = (u32)r->dr.xoffset,
                     .y0 = (u32)r->dr.yoffset,
                     .x1 = (u32)r->dr.xoffset + columns,
                     .y1 = (u32)r->dr.yoffset + rows,
                     .scol = table,
                     .srow = table + columns};
        tex_side(source, 0, 0, source_slice(r, k), &b.src);
        tex_side(destination, 0, 0, r->dr.zoffset + k, &b.dst);
        if (!g_renderer_up || !g_renderer->blit_mem || !g_renderer->blit_mem(&b))
            LOG_LIMIT(4, "nvn: the GPU could not gather a volume copy\n");
        else if (g_renderer->rt_reload)
            g_renderer->rt_reload(b.dst.addr);
    }
    return 1;
}
/* slice k of the copy r as the renderer's image blit, on the GPU, which converts between two formats as the 2D engine
   does: 1 when it did it. 0 when either texture takes no target, or the renderer can't (the source isn't a render
   target): s and d are the slice's surfaces then, with their bytes a pixel in *bs and *bd, else their formats are 0 */
static int blit_gpu(const NvnPCopyT2T* r, i32 k, Surf2D* s, Surf2D* d, u32* bs, u32* bd) {
    *bs = *bd = 0;
    if (!surf2d(r->src, &r->sv, r->has_sv, source_slice(r, k), s, bs) ||
        !surf2d(r->dst, &r->dv, r->has_dv, r->dr.zoffset + k, d, bd)) {
        s->format = d->format = 0;
        return 0;
    }
    double sdx = (double)r->sr.width / r->dr.width;
    double sdy = (double)r->sr.height / r->dr.height;
    double sx = r->sr.xoffset, sy = r->sr.yoffset;
    if (r->flags & NVN_COPY_FLAGS_MIRROR_X_BIT) sx += r->sr.width, sdx = -sdx;
    if (r->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) sy += r->sr.height, sdy = -sdy;
    if (!g_renderer_up) return 0;
    /* Unscaled pixels of the same format retain the existing fast path: use an image already drawn there, else
       let DMA copy the bytes. Creating an image solely for an ordinary upload/copy would add needless work. */
    if (sdx == 1.0 && sdy == 1.0 && s->format == d->format && g_renderer->blit)
        return g_renderer->blit(s, d, r->dr.xoffset, r->dr.yoffset, r->dr.width, r->dr.height, sx, sy, sdx, sdy);
    if (g_renderer->blit_filter)
        return g_renderer->blit_filter(s, d, r->dr.xoffset, r->dr.yoffset, r->dr.width, r->dr.height, sx, sy, sdx, sdy,
                                       !!(r->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT));
    return g_renderer->blit &&
           g_renderer->blit(s, d, r->dr.xoffset, r->dr.yoffset, r->dr.width, r->dr.height, sx, sy, sdx, sdy);
}
/* A copy between textures' regions with scaling, conversion or axis reversal. The renderer's image path applies
   the explicit filter flag; its memory gather provides nearest sampling when no image path can take the source. */
static void blit_texture(const NvnPCopyT2T* r) {
    i32 depth = r->sr.depth > 0 ? r->sr.depth : 1;
    if (r->sr.width <= 0 || r->sr.height <= 0 || r->dr.width <= 0 || r->dr.height <= 0) return;
    double sdx = (double)r->sr.width / r->dr.width;
    double sdy = (double)r->sr.height / r->dr.height;
    const NvnTexture* source = NVN_OBJ(const NvnTexture, r->src);
    const NvnTexture* destination = NVN_OBJ(const NvnTexture, r->dst);
    TexPlane ps, pd;
    int memory =
        tex_plane(source, r->has_sv ? &r->sv : NULL, &ps) && tex_plane(destination, r->has_dv ? &r->dv : NULL, &pd);
    u32 source_format = r->has_sv && (r->sv.set & NVN_VIEW_FORMAT) ? r->sv.format : source->d.format;
    u32 destination_format = r->has_dv && (r->dv.set & NVN_VIEW_FORMAT) ? r->dv.format : destination->d.format;
    LOG_LIMIT(1, "nvn: the first texture blit, %dx%d to %dx%d\n", r->sr.width, r->sr.height, r->dr.width, r->dr.height);
    for (i32 k = 0; k < depth; k++) {
        Surf2D s, d;
        u32 bs, bd;
        /* the destination target holds the pixels: nothing to load from memory (fermi2d.c's too) */
        if (blit_gpu(r, k, &s, &d, &bs, &bd)) continue;
        if (memory) {
            NvnPCopyT2T slice = *r;
            slice.sr.zoffset = source_slice(r, k);
            slice.dr.zoffset = r->dr.zoffset + k;
            slice.sr.depth = slice.dr.depth = 1;
            slice.flags &= ~NVN_COPY_FLAGS_MIRROR_Z_BIT;
            if (copy_memory(&slice, &ps, &pd, source_format, destination_format)) continue;
        }
        if (!s.format) {
            LOG_LIMIT(4, "nvn: a texture blit of a texture no render target takes isn't replayed\n");
            return;
        }
        if (!bs || bs != bd || !g_renderer_up || !g_renderer->blit_mem ||
            (r->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT)) {
            LOG_LIMIT(4, "nvn: a texture blit from format %#x to %#x isn't replayed\n", s.format, d.format);
            continue;
        }
        /* the destination rectangle within the destination, each column and row its source's, nearest */
        GpuBlit b = {0};
        b.x0 = r->dr.xoffset > 0 ? (u32)r->dr.xoffset : 0;
        b.y0 = r->dr.yoffset > 0 ? (u32)r->dr.yoffset : 0;
        b.x1 = (u32)((i64)r->dr.xoffset + r->dr.width < (i64)d.width ? (i64)r->dr.xoffset + r->dr.width : d.width);
        b.y1 = (u32)((i64)r->dr.yoffset + r->dr.height < (i64)d.height ? (i64)r->dr.yoffset + r->dr.height : d.height);
        if (b.x0 >= b.x1 || b.y0 >= b.y1) continue;
        u32 n = b.x1 - b.x0;
        if (n > NVN_BLIT_MAX || b.y1 - b.y0 > NVN_BLIT_MAX)
            fatal("nvn: a texture blit %u pixels wide and %u high, larger than the %u a side nvn holds", n, b.y1 - b.y0,
                  NVN_BLIT_MAX);
        u32* tab = g_nvn.copy.blit; /* the GPU thread's: blit_mem copies the tables before it returns */
        for (u32 i = 0; i < n; i++) {
            double position = ((double)((i64)b.x0 + i - r->dr.xoffset) + 0.5) * sdx;
            double at = r->sr.xoffset + (r->flags & NVN_COPY_FLAGS_MIRROR_X_BIT ? r->sr.width - position : position);
            tab[i] = at <= 0 ? 0 : at >= (double)s.width ? s.width - 1 : (u32)at;
        }
        for (u32 i = b.y0; i < b.y1; i++) {
            double position = ((double)((i64)i - r->dr.yoffset) + 0.5) * sdy;
            double at = r->sr.yoffset + (r->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT ? r->sr.height - position : position);
            tab[n + i - b.y0] = at <= 0 ? 0 : at >= (double)s.height ? s.height - 1 : (u32)at;
        }
        b.src = blit_plane(&s, bs);
        b.dst = blit_plane(&d, bd);
        b.bpp = bs;
        b.scol = tab;
        b.srow = tab + n;
        if (!g_renderer->blit_mem(&b))
            LOG_LIMIT(4, "nvn: the GPU could not do a texture blit, skipped\n");
        else if (g_renderer->rt_reload)
            g_renderer->rt_reload(d.addr);
    }
}
/* between two textures' regions of the same size and block bytes */
static void copy_texture_texture(const NvnPCopyT2T* r, const NvnTexture* s, const NvnTexture* d) {
    NvnPCopyT2T regions = *r;
    regions.sr = copy_region(s, &r->sr);
    regions.dr = copy_region(d, &r->dr);
    r = &regions;
    i32 depth = r->sr.depth > 0 ? r->sr.depth : 1;
    /* a multisample resolve (Downsample): the 2D engine's blit of the source's samples onto the destination's
       pixels, which the renderer resolves on the GPU when the source is its multisampled target (vk_blit2d) */
    if (r->flags & NVN_COPY_RESOLVE) {
        NvnPCopyT2T q = *r;
        u32 mode = nvn_tex_msaa(s->d.samples);
        i32 bx = (i32)(1u << ds_msaa_log2_x(mode)), by = (i32)(1u << ds_msaa_log2_y(mode));
        q.sr.xoffset *= bx;
        q.sr.width *= bx;
        q.sr.yoffset *= by;
        q.sr.height *= by;
        blit_texture(&q);
        return;
    }
    TexPlane ps, pd;
    if (!tex_plane(s, r->has_sv ? &r->sv : NULL, &ps) || !tex_plane(d, r->has_dv ? &r->dv : NULL, &pd)) return;
    u32 source_format = r->has_sv && (r->sv.set & NVN_VIEW_FORMAT) ? r->sv.format : s->d.format;
    u32 destination_format = r->has_dv && (r->dv.set & NVN_VIEW_FORMAT) ? r->dv.format : d->d.format;
    int transform = r->sr.width != r->dr.width || r->sr.height != r->dr.height ||
                    (r->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT));
    if ((ps.volume || pd.volume) && (transform || source_format != destination_format) &&
        copy_memory(r, &ps, &pd, source_format, destination_format)) {
        return;
    }
    /* Non-renderable COPY2D formats (RGBA4 and the RGB16 packed formats) can still be transformed as exact bytes.
       Color conversion also uses the memory gather when either format has no attachment representation. */
    int sd = 0, dd = 0;
    if ((transform || source_format != destination_format) &&
        (!nvn_rt_format(source_format, &sd) || !nvn_rt_format(destination_format, &dd)) &&
        copy_memory(r, &ps, &pd, source_format, destination_format))
        return;
    if (r->sr.width != r->dr.width || r->sr.height != r->dr.height || ps.bpb != pd.bpb || ps.bw != pd.bw ||
        ps.bhp != pd.bhp ||
        (r->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT | NVN_COPY_FLAGS_LINEAR_FILTER_BIT))) {
        blit_texture(r);
        return;
    }
    if (r->sr.width <= 0 || r->sr.height <= 0) return;
    GpuDmaOp o = {0};
    region_lines(&ps, r->sr.width, r->sr.height, &o);
    for (i32 k = 0; k < depth; k++) {
        /* The game's driver copies between textures with the 2D engine, whose blit the renderer does between its
           images. A render target over the source has pixels that guest memory doesn't (a packed depth and stencil
           target never goes to memory), and between two formats of the same bytes a pixel the engine converts each
           pixel (a scene's R11G11B10F copied into its RGBA8 window texture), so a copy between targets is that blit.
           Else it is the DMA engine's, through memory */
        Surf2D s2, d2;
        u32 bs, bd;
        if (blit_gpu(r, k, &s2, &d2, &bs, &bd)) continue;
        if (source_format != destination_format) {
            /* A failed image conversion must not become a raw same-size byte copy. */
            NvnPCopyT2T slice = *r;
            slice.sr.zoffset = source_slice(r, k);
            slice.dr.zoffset = r->dr.zoffset + k;
            slice.sr.depth = slice.dr.depth = 1;
            slice.flags &= ~NVN_COPY_FLAGS_MIRROR_Z_BIT;
            if (!copy_memory(&slice, &ps, &pd, source_format, destination_format))
                LOG_LIMIT(4, "nvn: a texture conversion from format %#x to %#x is unsupported\n", source_format,
                          destination_format);
            continue;
        }
        tex_side(&ps, r->sr.xoffset, r->sr.yoffset, source_slice(r, k), &o.src);
        tex_side(&pd, r->dr.xoffset, r->dr.yoffset, r->dr.zoffset + k, &o.dst);
        launch(&o);
    }
}

/* n bytes between buffers, as lines of up to 64 KiB */
static void copy_buffer_buffer(u64 src, u64 dst, u64 n) {
    const u32 line = 1u << 16;
    while (n) {
        u64 lines = n / line;
        GpuDmaOp o = {0};
        o.multi = 1;
        if (lines) {
            o.width = line;
            o.lines = lines > 1024 ? 1024 : (u32)lines;
        } else {
            o.width = (u32)n;
            o.lines = 1;
        }
        o.line_in = o.line_out = o.width;
        o.src.addr = src;
        o.src.pitch = o.width;
        o.dst.addr = dst;
        o.dst.pitch = o.width;
        launch(&o);
        src += (u64)o.width * o.lines;
        dst += (u64)o.width * o.lines;
        n -= (u64)o.width * o.lines;
    }
}

/* n bytes at dst filled with the 32-bit value, as the DMA engine fills: its remap writes constant A into every
   component, reading nothing */
static void fill_buffer(u64 dst, u64 n, u32 value) {
    const u32 line = 1u << 14; /* elements of 4 bytes a line */
    n /= 4;
    while (n) {
        u64 lines = n / line;
        GpuDmaOp o = {0};
        o.multi = o.remap = o.fill = 1;
        o.cs = 4;
        o.ns = o.nd = 1;
        o.sel[0] = 4; /* constant A */
        o.const_a = value;
        o.width = lines ? line : (u32)n;
        o.lines = lines ? (lines > 1024 ? 1024 : (u32)lines) : 1;
        o.line_in = o.line_out = o.width * 4;
        o.dst.addr = dst;
        o.dst.pitch = o.line_out;
        launch(&o);
        dst += (u64)o.line_out * o.lines;
        n -= (u64)o.width * o.lines;
    }
}

int nvn_copy_record(u32 op, u64 payload, u32 size, i64 stride[2]) {
    (void)size;
    switch (op) {
        case OP_COPY_STRIDE: {
            const NvnPCopyStride* r = NVN_OBJ(const NvnPCopyStride, payload);
            stride[r->image ? 1 : 0] = r->stride;
            return 1;
        }
        case OP_COPY_B2B: {
            const NvnPCopyB2B* r = NVN_OBJ(const NvnPCopyB2B, payload);
            copy_buffer_buffer(r->src, r->dst, r->size);
            return 1;
        }
        case OP_CLEAR_BUF: {
            const NvnPClearBuf* r = NVN_OBJ(const NvnPClearBuf, payload);
            fill_buffer(r->address, r->size, r->value);
            return 1;
        }
        case OP_COPY_B2T:
        case OP_COPY_T2B: {
            NvnPCopyB2T r;
            memcpy(&r, GP(payload), sizeof r);
            if (!r.texture) return 1;
            NvnTexture t = {0}; /* past the snapshot's bytes */
            memcpy(&t, GP(r.texture), NVN_TEX_SNAP);
            copy_buffer_texture(&r, &t, op == OP_COPY_B2T, stride, NULL);
            return 1;
        }
        case OP_COPY_T2T: {
            NvnPCopyT2T r;
            memcpy(&r, GP(payload), sizeof r);
            if (!r.src || !r.dst) return 1;
            NvnTexture s = {0}, d = {0}; /* past the snapshots' bytes */
            memcpy(&s, GP(r.src), NVN_TEX_SNAP);
            memcpy(&d, GP(r.dst), NVN_TEX_SNAP);
            copy_texture_texture(&r, &s, &d);
            return 1;
        }
    }
    return 0;
}

/* ---- the CPU's texel writes and reads */
/* A copy between a texture's region and a buffer: the region (the buffer's address in r.buffer for a read), with the
   texture snapshot below for its texture, and the buffer's row and image strides */
typedef struct {
    NvnPCopyB2T r;
    NvnTexture t;
    i64 stride[2];
} TexelCopy;
/* the copy of the region at guest address region of texture t (its view v, 0 for none), with rows row bytes apart and
   slices image bytes apart (0 for tightly packed): 1 and in *span the bytes of the buffer it covers, 0 when the
   runtime can't lay it out */
static int texel_copy(u64 t, u64 v, u64 region, i64 row, i64 image, TexelCopy* x, u64* span) {
    *x = (TexelCopy){0};
    if (row < 0 || image < 0) return 0; /* negative pitches have no supported GPU-copy representation */
    memcpy(&x->t, GP(t), sizeof x->t);
    memcpy(&x->r.r, GP(region), sizeof x->r.r);
    if (v) {
        memcpy(&x->r.view, GP(v), sizeof x->r.view);
        x->r.has_view = 1;
    }
    TexPlane p;
    if (!tex_plane(&x->t, x->r.has_view ? &x->r.view : NULL, &p) || x->r.r.width <= 0 || x->r.r.height <= 0) return 0;
    NVNcopyRegion r = copy_region(&x->t, &x->r.r);
    u64 width = ((u64)r.width + (u64)p.bw - 1) / (u64)p.bw * p.bpb;
    u64 lines = ((u64)r.height + (u64)p.bhp - 1) / (u64)p.bhp;
    u64 depth = r.depth > 0 ? (u64)r.depth : 1;
    u64 pitch = row ? (u64)row : width;
    if (pitch > INT64_MAX || (!image && lines > (u64)INT64_MAX / pitch)) return 0;
    u64 slice = image ? (u64)image : pitch * lines;
    if (lines - 1 > (UINT64_MAX - width) / pitch) return 0;
    u64 last_slice = pitch * (lines - 1) + width;
    if (depth - 1 > (UINT64_MAX - last_slice) / slice) return 0;
    x->stride[0] = (i64)pitch;
    x->stride[1] = (i64)slice;
    *span = slice * (depth - 1) + last_slice;
    return 1;
}
/* the texture's whole storage in guest memory: a copy reads a part of it, and the storage is what a write changes */
static int texel_storage(const NvnTexture* t, u64* base, u64* cpu, u64* size) {
    NvnTexLayout l;
    u64 at = 0;
    if (t->magic != NVN_MAGIC('T', 'E', 'X', 0) || !t->gpu) return 0;
    nvn_tex_layout(&t->d, &l);
    if (!l.size) return 0;
    /* the CPU bytes of the storage: one run of the GPU's page table, so that one CPU range is the range the read
       touches (a sparse texture's tiles lie where their pages map them) */
    if (gmmu_run(t->gpu, l.size, &at) != l.size || !at) return 0;
    *base = t->gpu;
    *cpu = at;
    *size = l.size;
    return 1;
}
/* the GPU range the texture's storage covers, whether or not the CPU's pages of it are one run: a texel write holds
   the bytes it changes in guest memory, and a read only needs the GPU's side of that range (texel_storage) */
static int texel_gpu_range(const NvnTexture* t, u64* base, u64* size) {
    NvnTexLayout l;
    if (t->magic != NVN_MAGIC('T', 'E', 'X', 0) || !t->gpu) return 0;
    nvn_tex_layout(&t->d, &l);
    if (!l.size) return 0;
    *base = t->gpu;
    *size = l.size;
    return 1;
}
/* A texel write in flight to the GPU thread: one block, the copy and the source's bytes as they were when the game
   wrote. Its size is the game's (a whole texture's upload), and how many are in flight at once is how far the GPU
   thread is behind, so it is the heap's, not a pool's */
typedef struct {
    TexelCopy c;
    u8 bytes[];
} TexelWrite;
static void texel_write(void* arg) {
    TexelWrite* w = (TexelWrite*)arg;
    copy_buffer_texture(&w->c.r, &w->c.t, 1, w->c.stride, w->bytes);
    free(w);
}
void nvn_write_texels(u64 t, u64 v, u64 region, u64 src, i64 row, i64 image) {
    TexelCopy x;
    u64 span;
    if (!texel_copy(t, v, region, row, image, &x, &span)) {
        LOG_LIMIT(4, "nvn: a texel write into texture %llx (format %#x, %dx%d) the runtime can't lay out\n",
                  (unsigned long long)t, x.t.d.format, x.r.r.width, x.r.r.height);
        return;
    }
    u64 base = 0, cpu, storage = 0;
    if (!texel_storage(&x.t, &base, &cpu, &storage)) {
        /* a storage the CPU's page table doesn't map in one run: the readback cache needs the CPU side, but its GPU
           range is all a read's gate compares. Without it the write would hold every GPU range (a texture whose
           pages the table splits one held every readback of the frame back from the cache) */
        __atomic_add_fetch(&g_nvn.copy.write_whole, 1, __ATOMIC_RELAXED);
        if (!texel_gpu_range(&x.t, &base, &storage)) { /* no storage to name at all: every read waits for the copy */
            base = 0;
            storage = ~0ull;
        }
    }
    TexelWrite* w = span <= SIZE_MAX - sizeof *w ? (TexelWrite*)malloc(sizeof *w + (size_t)span) : NULL;
    if (!w) fatal("nvn: out of memory for a texel write's %llu bytes", (unsigned long long)span);
    w->c = x;
    memcpy(w->bytes, GP(src), span); /* the source's whole span, read as the game writes it */
    u64 calls = __atomic_add_fetch(&g_nvn.copy.write_calls, 1, __ATOMIC_RELAXED);
    if (calls == 1 || !(calls % 1024))
        LOG("nvn: texel writes %llu, texture %llx region (%d,%d,%d) %dx%d, %llu bytes\n",
            (unsigned long long)calls, (unsigned long long)t, x.r.r.xoffset, x.r.r.yoffset,
            x.r.r.zoffset, x.r.r.width, x.r.r.height, (unsigned long long)span);
    gpu_call_early_write(texel_write, w, base, storage);
}

void nvn_copy_early(void) {
    g_nvn.copy.in_stream = 1;
    gpu_run_early();
    g_nvn.copy.in_stream = 0;
}

/* A texel read: the copy, on the stack of the game's thread, which waits for the GPU thread's increment of syncpt
   after it */
typedef struct {
    TexelCopy c; /* the destination at c.r.buffer, guest memory [dst, dst + span) */
    u64 dst, span;
    u32 syncpt;
    u64 base, cpu, storage; /* the texture's storage (GPU and CPU addresses), when the read's bytes are kept (0: not) */
    int slot;          /* the cache slot the bytes go to, -1 when the read isn't kept */
    int stamp_ok;      /* the GPU thread took stamp in the copy's place in the stream */
    RendererMemStamp stamp;
} TexelRead;
/* whether all of guest memory [a, a + size) is GPU-owned, trapped until the CPU touches it */
static int dst_owned(u64 a, u64 size) {
    OwnRange o[8];
    u32 n = own_lookup(a, size, o, sizeof o / sizeof *o), i;
    u64 at = a;
    if (!n || n > sizeof o / sizeof *o) return 0;
    for (i = 0; i < n; i++) {
        if (o[i].addr != at) return 0;
        at += o[i].size;
    }
    return at == a + size;
}
static void texel_read(void* arg) {
    TexelRead* r = (TexelRead*)arg;
    /* the texture's storage as the stream has it here, before the copy: what the kept bytes stand for */
    if (r->slot >= 0 && g_renderer->mem_stamp)
        r->stamp_ok = g_renderer->mem_stamp(r->slot, r->base, r->cpu, r->storage, &r->stamp);
    copy_buffer_texture(&r->c.r, &r->c.t, 0, r->c.stride, NULL);
    if (g_nvn.copy.in_stream) {
        /* Inside a submission, whose stream holds its releases until it stops (release.c): a release of its own
           would wait for the stream's end, and stream_end here would let the stream's releases go before the
           commands after them read guest memory. The destination the copy made GPU-owned needs no release: the game's
           read of it faults and lands what the GPU wrote (memory/own.c). Else the increment waits for the stream's end */
        if (dst_owned(r->dst, r->span)) {
            syncpt_incr(r->syncpt);
            return;
        }
        if (g_renderer->stream_incr)
            g_renderer->stream_incr(r->syncpt);
        else
            syncpt_incr(r->syncpt);
        return;
    }
    if (g_renderer->stream_incr) /* once the copy is done */
        g_renderer->stream_incr(r->syncpt);
    else
        syncpt_incr(r->syncpt);
    /* The renderer holds a stream's releases until the stream stops (release.c), and this call runs between jobs,
       where no job's end lets them go. Held, the increment waited for the next job, which the waiting thread was
       often the one to submit: the game stopped with the releases queued and the GPU idle */
    if (g_renderer->stream_end) g_renderer->stream_end();
}
/* The destinations of texel reads stay mapped in the GPU's page table between reads, a few of them (a game that reads
   one texel 30000 times reads into the same few bytes): each map and unmap made the index of the GPU's mappings
   (nvdrv.c gmmu_aliases) build again, and the build was a third of two threads' time. One read at a time holds the
   lock from the lookup to the copy's end, so no read frees the mapping another one uses */
#define READ_MAPS 4
static struct {
    PMutex lock;
    u64 first[READ_MAPS], size[READ_MAPS], va[READ_MAPS];
    u32 next;
} g_read_maps = {.lock = PMUTEX_INIT};
/* whether the guest has all of [a, a + size) mapped and writable, as when the mapping was made */
static int dst_writable(u64 a, u64 size) {
    u64 end = a + size;
    while (a < end) {
        MemBlock b;
        mem_query(a, &b);
        if (b.state == MS_FREE || !(b.perm & PERM_W)) return 0;
        a = b.addr + b.size;
    }
    return 1;
}
/* ---- the reads' cache */
/* A readback's copy lands the texture's bytes in the game's destination through the GPU thread's stream, 300 us a
   call, mostly the round trip. The game reads the same region again and again with nothing written between. An entry
   is one read's destination bytes with the stamp of the texture's storage that the GPU thread took in the copy's
   place in the stream (Renderer.mem_stamp): a read is the entry's when nothing wrote the storage since, and the
   destination gets the bytes from host memory instead of through the GPU (docs/TODO-INKYPAINT.md) */
#define READ_CACHE 24
#define READ_CACHE_MOST 4096 /* the most bytes one entry keeps: a read of a big region changes each frame and never hits, so it is not cached */
typedef struct {
    int used;            /* a slot in use: the key and the stamp are set */
    int busy;            /* a copy of its watch's read is in flight: its key and stamp aren't yet the new read's */
    u64 texture;         /* the texture object */
    u64 base, cpu, storage; /* the texture's storage in guest memory, at its GPU and CPU addresses */
    NvnView vd;          /* the view's fields, when view isn't 0 */
    NVNcopyRegion r;     /* the region, as copy_region lays it out */
    i64 row, image;      /* the copy's row and image strides */
    u64 span;            /* the read's bytes */
    NvnTexDesc d;        /* the texture's description, and its initialization's serial: the same object reused with
                            another description is another texture */
    u64 serial;
    u32 flags;           /* the copy's flags */
    RendererMemStamp stamp;
    u64 seen;            /* when it was last used, as the cache's count */
    u64 cap;             /* bytes of the buffer */
    u8* bytes;           /* the read's destination at span bytes */
} ReadEntry;
/* the parts of a read that its bytes depend on: the same texture, view, region and layout give the same bytes,
   wherever they go */
typedef struct {
    u64 texture, base, cpu, storage, span, serial;
    NvnTexDesc d;
    NvnView vd;
    NVNcopyRegion r;
    i64 row, image;
    u32 flags;
} ReadKey;
static struct {
    PMutex lock;
    u64 count, tried, hits, miss[8], lvl[7];
    ReadEntry e[READ_CACHE];
} g_rc = {.lock = PMUTEX_INIT};
static void read_key(const TexelCopy* c, u64 t, u64 v, u64 base, u64 cpu, u64 storage, u64 span, ReadKey* k) {
    memset(k, 0, sizeof *k);
    k->texture = t;
    k->base = base;
    k->cpu = cpu;
    k->storage = storage;
    k->span = span;
    k->r = copy_region(&c->t, &c->r.r);
    k->row = c->stride[0];
    k->image = c->stride[1];
    k->d = c->t.d;
    k->serial = c->t.serial;
    k->flags = (u32)c->r.flags;
    if (v) k->vd = c->r.view;
}
static int read_key_same(const ReadEntry* e, const ReadKey* k) {
    if (e->texture != k->texture || e->base != k->base || e->storage != k->storage ||
        e->cpu != k->cpu || e->span != k->span || e->row != k->row || e->image != k->image || e->flags != k->flags ||
        e->serial != k->serial ||
        memcmp(&e->d, &k->d, sizeof e->d) != 0 || memcmp(&e->r, &k->r, sizeof e->r) != 0)
        return 0;
    return memcmp(&e->vd, &k->vd, sizeof e->vd) == 0;
}
/* The read's bytes from the cache, into the game's destination: 1 when an entry is the read's and nothing wrote the
   texture's storage since its stamp. 0 to make the copy on the GPU, with a slot reserved for its bytes (-1: none) */
static int read_begin(const ReadKey* k, u64 dst, u64 span, int* slot, u64 wr0) {
    int hit = 0, same, match = -1;
    *slot = -1;
    pm_lock(&g_rc.lock);
    for (int i = 0; i < READ_CACHE; i++) {
        ReadEntry* e = &g_rc.e[i];
        if (!e->used || e->busy || !read_key_same(e, k)) continue;
        e->seen = ++g_rc.count;
        match = i; /* its bytes are the read's, but not what the storage holds now: its slot takes the copy's */
        same = g_renderer->mem_stamp_same ? g_renderer->mem_stamp_same(i, k->base, k->cpu, k->storage, &e->stamp) : 2;
        if (same)
            __atomic_add_fetch(&g_rc.miss[same & 7], 1, __ATOMIC_RELAXED); /* the log's misses, by what changed */
        else if (gpu_early_writes_seq() != wr0) {
            /* a texel write was queued while this read was being checked: the kept bytes are from before it, so the
               read goes to the GPU (its slot below becomes the copy's), and the seq check was captured outside */
        } else {
            own_acquire(dst, span); /* an older read's GPU copy holds these pages: land them first */
            memcpy(GP(dst), e->bytes, (size_t)span);
            hit = 1;
        }
        break;
    }
    if (!hit) {
        /* the slot the copy's bytes go to, reserved while it runs: the watch it names is this slot's. The read's own
           stale entry keeps it; else a free or the oldest one */
        int i, free_slot = match, oldest = -1; /* a matching entry was not busy: the loop skipped those */
        for (i = 0; free_slot < 0 && i < READ_CACHE; i++) {
            ReadEntry* e = &g_rc.e[i];
            if (e->busy) continue;
            if (!e->used) {
                free_slot = i;
                break;
            }
            if (oldest < 0 || e->seen < g_rc.e[oldest].seen) oldest = i;
        }
        if (free_slot < 0) free_slot = oldest;
        if (free_slot >= 0) {
            g_rc.e[free_slot].busy = 1;
            *slot = free_slot;
        }
    }
    pm_unlock(&g_rc.lock);
    return hit;
}
/* how far the best of the entries agrees with the read's key: the field that keeps it from matching (the log's
   levels) */
static int read_level(const ReadEntry* e, const ReadKey* k) {
    if (e->texture != k->texture) return 0;
    if (e->base != k->base || e->storage != k->storage) return 1;
    if (memcmp(&e->d, &k->d, sizeof e->d) != 0) return 2;
    if (e->serial != k->serial) return 3;
    if (memcmp(&e->vd, &k->vd, sizeof e->vd) != 0) return 4;
    if (e->cpu != k->cpu || e->row != k->row || e->image != k->image || e->span != k->span ||
        e->flags != k->flags || memcmp(&e->r, &k->r, sizeof e->r) != 0)
        return 5;
    return 6;
}
static void read_levels(const ReadKey* k) {
    int best = 0;
    pm_lock(&g_rc.lock);
    for (int i = 0; i < READ_CACHE; i++)
        if (g_rc.e[i].used) {
            int l = read_level(&g_rc.e[i], k);
            if (l > best) best = l;
        }
    __atomic_add_fetch(&g_rc.lvl[best], 1, __ATOMIC_RELAXED);
    pm_unlock(&g_rc.lock);
}
/* the read's destination bytes kept in its slot, with the stamp the GPU thread took of the storage */
static void read_keep(int slot, const ReadKey* k, u64 dst, u64 span, const RendererMemStamp* st) {
    ReadEntry* e;
    own_acquire(dst, span); /* the copy made the destination GPU-owned: land it, then read it */
    pm_lock(&g_rc.lock);
    e = &g_rc.e[slot];
    if (e->cap < span) {
        u8* p = (u8*)realloc(e->bytes, (size_t)span);
        if (!p) { /* the entry keeps what it had: the read goes through the GPU again next time */
            e->used = 0;
            e->busy = 0;
            pm_unlock(&g_rc.lock);
            return;
        }
        e->bytes = p;
        e->cap = span;
    }
    e->used = 1;
    e->busy = 0;
    e->texture = k->texture;
    e->base = k->base;
    e->cpu = k->cpu;
    e->storage = k->storage;
    e->vd = k->vd;
    e->r = k->r;
    e->row = k->row;
    e->image = k->image;
    e->span = span;
    e->d = k->d;
    e->serial = k->serial;
    e->flags = k->flags;
    e->stamp = *st;
    e->seen = ++g_rc.count;
    memcpy(e->bytes, GP(dst), (size_t)span);
    pm_unlock(&g_rc.lock);
}

void nvn_read_texels(u64 t, u64 v, u64 region, u64 dst, i64 row, i64 image) {
    u64 started = plat_ns();
    TexelRead r;
    ReadKey key;
    u64 span, base = 0, cpu = 0, storage = 0;
    int keep, slot = -1;
    if (!texel_copy(t, v, region, row, image, &r.c, &span)) {
        LOG_LIMIT(4, "nvn: a texel read from texture %llx (format %#x) the runtime can't lay out\n",
                  (unsigned long long)t, r.c.t.d.format);
        return;
    }
    /* The cache, when no early texel write holds the storage (gpu_early_write_blocks): a texel write made before this
       read lands before a copy of it would, and before these bytes */
    keep = span && span <= READ_CACHE_MOST && texel_storage(&r.c.t, &base, &cpu, &storage) && dst_writable(dst, span);
    if (keep) {
        read_key(&r.c, t, v, base, cpu, storage, span, &key);
        __atomic_add_fetch(&g_rc.tried, 1, __ATOMIC_RELAXED);
        read_levels(&key);
        u64 wr = gpu_early_writes_seq(); /* a texel write queued after this invalidates the read's cache answer */
        if (gpu_early_write_blocks(base, storage)) __atomic_add_fetch(&g_nvn.copy.read_gate, 1, __ATOMIC_RELAXED);
        else if (read_begin(&key, dst, span, &slot, wr)) {
            __atomic_add_fetch(&g_rc.hits, 1, __ATOMIC_RELAXED);
            return;
        }
    }
    r.base = base;
    r.cpu = cpu;
    r.storage = keep ? storage : 0;
    r.slot = slot;
    r.stamp_ok = 0;
    /* the destination, mapped in the GPU's page table while the copy runs: the GPU writes it, and the CPU's read of
       it lands what the GPU wrote (a readback of host-cached memory the GPU copied into, gpu/vk/owned.c) */
    u64 first = dst & ~0xfffull;
    if (span > UINT64_MAX - dst || dst + span - first > UINT64_MAX - 0xfff)
        fatal("nvn: a texel readback's destination span overflows the guest address space");
    u64 size = (dst + span - first + 0xfff) & ~0xfffull;
    pm_lock(&g_read_maps.lock);
    u32 map = 0;
    while (map < READ_MAPS && !(g_read_maps.va[map] && g_read_maps.first[map] == first && g_read_maps.size[map] == size))
        map++;
    if (map < READ_MAPS && !dst_writable(first, size)) { /* the game has unmapped it since: map it afresh when it is back */
        gmmu_space_free(g_read_maps.va[map], g_read_maps.size[map]);
        g_read_maps.va[map] = 0;
        map = READ_MAPS;
    }
    if (map == READ_MAPS) {
        map = g_read_maps.next++ % READ_MAPS;
        if (g_read_maps.va[map]) gmmu_space_free(g_read_maps.va[map], g_read_maps.size[map]);
        g_read_maps.va[map] = gmmu_space_alloc(size, 0x1000);
        if (!g_read_maps.va[map])
            fatal("nvn: no GPU address space left for a texel read of %llu bytes", (unsigned long long)span);
        gmmu_space_map(g_read_maps.va[map], first, size);
        g_read_maps.first[map] = first;
        g_read_maps.size[map] = size;
    }
    u64 va = g_read_maps.va[map];
    r.c.r.buffer = va + (dst - first);
    u64 mapped = plat_ns();
    pm_lock(&g_nvn.copy.read_lock);
    if (!g_nvn.copy.read_syncpt) g_nvn.copy.read_syncpt = syncpt_alloc();
    r.syncpt = g_nvn.copy.read_syncpt;
    r.dst = dst;
    r.span = span;
    u32 value = syncpt_promise(r.syncpt, 1);
    gpu_call_early(texel_read, &r);
    pm_unlock(&g_nvn.copy.read_lock);
    u64 wait_started = plat_ns();
    syncpt_wait(g_nvn.copy.read_syncpt, value, -1);
    u64 waited = plat_ns() - wait_started;
    pm_unlock(&g_read_maps.lock);
    u64 finished = plat_ns();
    if (r.stamp_ok)
        read_keep(r.slot, &key, dst, span, &r.stamp);
    else if (r.slot >= 0) { /* the stamp wasn't taken: the slot goes back */
        pm_lock(&g_rc.lock);
        g_rc.e[r.slot].busy = 0;
        pm_unlock(&g_rc.lock);
    }
    __atomic_add_fetch(&g_nvn.copy.read_map_ns, mapped - started, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_nvn.copy.read_queue_ns, wait_started - mapped, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_nvn.copy.read_free_ns, finished - wait_started - waited, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_nvn.copy.read_bytes, span, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_nvn.copy.read_ns, plat_ns() - started, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_nvn.copy.read_wait_ns, waited, __ATOMIC_RELAXED);
    u64 calls = __atomic_add_fetch(&g_nvn.copy.read_calls, 1, __ATOMIC_RELAXED);
    if (calls == 1 || !(calls % 1024)) {
        LOG("nvn: texel readbacks %llu calls, %llu bytes, %.3f s in calls, %.3f s waiting for GPU; last %dx%d format %#x\n",
            (unsigned long long)calls,
            (unsigned long long)__atomic_load_n(&g_nvn.copy.read_bytes, __ATOMIC_RELAXED),
            (double)__atomic_load_n(&g_nvn.copy.read_ns, __ATOMIC_RELAXED) / 1e9,
            (double)__atomic_load_n(&g_nvn.copy.read_wait_ns, __ATOMIC_RELAXED) / 1e9,
            r.c.r.r.width, r.c.r.r.height, r.c.t.d.format);
        LOG("nvn: readback phases mapping %.3f s, queueing %.3f s, cleanup %.3f s\n",
            (double)__atomic_load_n(&g_nvn.copy.read_map_ns, __ATOMIC_RELAXED) / 1e9,
            (double)__atomic_load_n(&g_nvn.copy.read_queue_ns, __ATOMIC_RELAXED) / 1e9,
            (double)__atomic_load_n(&g_nvn.copy.read_free_ns, __ATOMIC_RELAXED) / 1e9);
        LOG("nvn: last readback texture %llx region (%d,%d,%d) %dx%d, view %llx, serial %llu, storage %llx+%llx, "
            "span %llu, row %lld image %lld, destination %llx\n",
            (unsigned long long)t, r.c.r.r.xoffset, r.c.r.r.yoffset, r.c.r.r.zoffset, r.c.r.r.width, r.c.r.r.height,
            (unsigned long long)v, (unsigned long long)r.c.t.serial, (unsigned long long)base,
            (unsigned long long)storage, (unsigned long long)span, (long long)row, (long long)image,
            (unsigned long long)dst);
    }
}

void nvn_readback_report(void) {
    u64 calls = __atomic_load_n(&g_nvn.copy.read_calls, __ATOMIC_RELAXED);
    u64 tried = __atomic_load_n(&g_rc.tried, __ATOMIC_RELAXED), hits = __atomic_load_n(&g_rc.hits, __ATOMIC_RELAXED);
    if (!calls && !tried) return;
    if (calls)
        LOG("shutdown: NVN texture readbacks %llu, %.3f s waiting for GPU, %.3f s mapping, %.3f s queueing\n",
            (unsigned long long)calls,
            (double)__atomic_load_n(&g_nvn.copy.read_wait_ns, __ATOMIC_RELAXED) / 1e9,
            (double)__atomic_load_n(&g_nvn.copy.read_map_ns, __ATOMIC_RELAXED) / 1e9,
            (double)__atomic_load_n(&g_nvn.copy.read_queue_ns, __ATOMIC_RELAXED) / 1e9);
    /* the reads that the cache could keep, and those it answered: the rest went through the GPU as before */
    if (tried)
        LOG("shutdown: NVN texel readbacks from the cache %llu of %llu that could be kept (%.1f%%);"
            " misses: key %llu, GPU pages %llu, surfaces %llu, CPU writes %llu, program writes %llu\n",
            (unsigned long long)hits, (unsigned long long)tried, 100.0 * (double)hits / (double)tried,
            (unsigned long long)(tried - hits - g_rc.miss[1] - g_rc.miss[2] - g_rc.miss[3] - g_rc.miss[4]),
            (unsigned long long)g_rc.miss[1], (unsigned long long)g_rc.miss[2], (unsigned long long)g_rc.miss[3],
            (unsigned long long)g_rc.miss[4]);
    if (tried)
        LOG("shutdown: readback keys agree by texture %llu, storage %llu, description %llu, serial %llu, view %llu,"
            " layout %llu, all %llu\n",
            (unsigned long long)g_rc.lvl[0], (unsigned long long)g_rc.lvl[1], (unsigned long long)g_rc.lvl[2],
            (unsigned long long)g_rc.lvl[3], (unsigned long long)g_rc.lvl[4], (unsigned long long)g_rc.lvl[5],
            (unsigned long long)g_rc.lvl[6]);
    if (__atomic_load_n(&g_nvn.copy.write_calls, __ATOMIC_RELAXED)) {
        u32 held_cap = 0, held = gpu_early_writes_held(&held_cap);
        LOG("shutdown: texel writes %llu, %llu of them without a one-run storage; reads the cache skipped for a write"
            " in flight %llu; %u of the %u ranges still held\n",
            (unsigned long long)__atomic_load_n(&g_nvn.copy.write_calls, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g_nvn.copy.write_whole, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g_nvn.copy.read_gate, __ATOMIC_RELAXED), held, held_cap);
    }
}
