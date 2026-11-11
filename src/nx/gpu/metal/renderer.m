/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/options.h"
#include "nx/runtime/main.h"
#include "nx/runtime/inkypaint_display.h"
#include "nx/hle/services/nvdrv.h"
#include "nx/memory/mem.h"
#include "nx/gpu/metal/utility_source.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>

static id<MTLRenderPipelineState> screen_pipeline[2];
static u64 last_shown;
static const char* start_failure(void) { return g_mtl.failure; }
static void mapping_begin(u64 address, u64 size, int full) {
    mt_lock();
    if (mt_mapping_results(address, size, full)) mt_release_drain();
    mt_surface_mapping(address, size, full);
}
static void mapping_end(void) {
    __atomic_add_fetch(&g_mtl.memory_epoch, 1, __ATOMIC_RELEASE);
    mt_unlock();
}
static void memory_changed(u64 address, u64 size) {
    (void)address;
    (void)size;
    __atomic_add_fetch(&g_mtl.memory_epoch, 1, __ATOMIC_RELEASE);
}
static int start(void) {
    MTL_SCOPE {
        g_mtl.device = MTLCreateSystemDefaultDevice();
        if (!g_mtl.device) {
            snprintf(g_mtl.failure, sizeof g_mtl.failure, "No Metal device is available");
            return 0;
        }
        if (!g_mtl.device.hasUnifiedMemory || g_mtl.device.argumentBuffersSupport != MTLArgumentBuffersTier2) {
            snprintf(g_mtl.failure, sizeof g_mtl.failure,
                     "Native Metal currently requires Apple silicon and tier 2 argument buffers");
            [g_mtl.device release];
            g_mtl.device = nil;
            return 0;
        }
        g_mtl.queue = [g_mtl.device newCommandQueueWithMaxCommandBufferCount:MTL_FLIGHTS + 2];
        NSError* error = nil;
        MTLCompileOptions* options = [[MTLCompileOptions alloc] init];
        options.languageVersion = MTLLanguageVersion2_3;
        g_mtl.utility = [g_mtl.device newLibraryWithSource:[NSString stringWithUTF8String:mt_utility_source]
                                                   options:options
                                                     error:&error];
        [options release];
        id<MTLFunction> fn = [g_mtl.utility newFunctionWithName:@"layout_copy"];
        g_mtl.layout = fn ? [g_mtl.device newComputePipelineStateWithFunction:fn error:&error] : nil;
        [fn release];
        if (!g_mtl.queue || !g_mtl.layout) {
            snprintf(g_mtl.failure, sizeof g_mtl.failure, "Metal startup: %s",
                     error ? error.localizedDescription.UTF8String : "command queue allocation failed");
            [g_mtl.layout release];
            [g_mtl.utility release];
            [g_mtl.queue release];
            [g_mtl.device release];
            g_mtl.layout = nil;
            g_mtl.utility = nil;
            g_mtl.queue = nil;
            g_mtl.device = nil;
            return 0;
        }
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&g_mtl.lock, &attr);
        pthread_mutexattr_destroy(&attr);
        g_mtl.budget = (u64)g_settings.metal_cache_budget << 20;
        const char* old = getenv("SNX_MTL_OLD");
        g_mtl.old = old ? (u32)strtoul(old, NULL, 0) : 0;
        if (g_mtl.old) LOG("metal: SNX_MTL_OLD=%u\n", g_mtl.old);
        const char* trace = getenv("SNX_MTL_TRACE");
        if (trace) {
            unsigned long long first = 0, count = 1;
            sscanf(trace, "%llu:%llu", &first, &count);
            g_mtl.trace_first = first;
            g_mtl.trace_count = count;
        }
        g_mtl.layer = (CAMetalLayer*)backend_metal_layer();
        if (g_mtl.layer) {
            [g_mtl.layer retain];
            g_mtl.layer.device = g_mtl.device;
            g_mtl.layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
            g_mtl.layer.framebufferOnly = YES;
            g_mtl.layer.maximumDrawableCount = 2;
            g_mtl.layer.displaySyncEnabled = g_settings.vsync;
            g_mtl.layer.allowsNextDrawableTimeout = YES;
        }
        g_shader_texture_arrays = 0;
        g_shader_texture_set_base = 0;
        g_shader_geometry = 0;
        g_shader_tessellation = 0;
        g_shader_output_layer = 0;
        g_shader_viewport_index = 0;
        g_shader_float16 = 1;
        g_shader_draw_parameters = 1;
        g_shader_quad = 1;
        g_shader_clock_scopes = 0;
        g_shader_maximal_reconvergence = 0;
        g_shader_structured_reconverges = 1;
        g_shader_no_contraction = g_settings.precise_float == 1;
        g_shader_fast_math_default = !g_shader_no_contraction;
        if (!g_shader_no_contraction)
            LOG("metal: automatic/fast shader math permits fused arithmetic (precise_float)\n");
        g_gpu_mapping_begin = mapping_begin;
        g_gpu_mapping_end = mapping_end;
        g_gpu_mem_changed = memory_changed;
        g_renderer_up = 1;
        LOG("metal: native device %s; %llu MiB surface budget, %u submissions in flight, %u MiB uploads per batch\n",
            g_mtl.device.name.UTF8String, (unsigned long long)(g_mtl.budget >> 20), MTL_FLIGHTS, MTL_BATCH_BYTES >> 20);
        return 1;
    }
}
static void draw(const DsState* ds, const DrawCall* dc, DrawOwner* o) {
    MTL_SCOPE {
        mt_lock();
        mt_render_draw(ds, dc, o);
        mt_unlock();
    }
}
static void clear(const DsState* ds, const DrawClear* c, const DrawOwner* o) {
    MTL_SCOPE {
        mt_lock();
        mt_render_clear(ds, c, o);
        mt_unlock();
    }
}
static void dispatch(const DispatchState* dx) {
    MTL_SCOPE {
        mt_lock();
        mt_render_compute(dx);
        mt_unlock();
    }
}
static void mem_need(u64 a, u64 n) {
    MTL_SCOPE {
        mt_lock();
        MT_TRACE("mem_need %llx, %llu bytes\n", (unsigned long long)a, (unsigned long long)n);
        mt_land_over(a, n);
        mt_unlock();
    }
}
static void idle(void) {
    MTL_SCOPE {
        mt_lock();
        MT_TRACE("idle\n");
        mt_why(MT_WHY_IDLE);
        mt_release_drain();
        mt_unlock();
    }
}
static void release_need(u64 a, u64 n) {
    MTL_SCOPE {
        mt_lock();
        MT_TRACE("release_need %llx, %llu bytes\n", (unsigned long long)a, (unsigned long long)n);
        mt_why(MT_WHY_IDLE);
        mt_release_need(a, n);
        mt_why(MT_WHY_OTHER);
        mt_unlock();
    }
}
static void stream_end(void) {
    MTL_SCOPE {
        mt_lock();
        /* The stream stops: its releases follow the commands it recorded, and nothing waits for them here. */
        mt_why(MT_WHY_STREAM);
        mt_release_gate();
        mt_why(MT_WHY_STREAM);
        mt_submit(0);
        mt_unlock();
    }
}
static void stream_incr(u32 id) {
    MTL_SCOPE {
        mt_lock();
        MT_TRACE("stream_incr %u\n", id);
        mt_release(0, NULL, 0, id);
        mt_unlock();
    }
}
static void release_write(u64 a, const void* data, u32 n) {
    MTL_SCOPE {
        mt_lock();
        MT_TRACE("release_write %llx, %u bytes\n", (unsigned long long)a, n);
        if (n)
            mt_release(a, data, n, 0);
        mt_unlock();
    }
}
static void barrier(int kind) {
    MTL_SCOPE {
        mt_lock();
        mt_end();
        MT_TRACE("barrier %d\n", kind);
        if (kind == 4) {
            mt_why(MT_WHY_BARRIER);
            mt_release_drain();
        }
        mt_unlock();
    }
}
static void rt_flush(u64 a) {
    MTL_SCOPE {
        mt_lock();
        MtSurface* s = mt_surface_find(a, 0);
        MT_NOTE("rt_flush");
        if (s) mt_surface_flush(s);
        mt_unlock();
    }
}
/* SNX_MTL_RT_DUMP=dir: the passes of frame SNX_MTL_RT_DUMP_AT (1500 by default) as pictures, to find the pass
   where a frame goes wrong, as the Vulkan renderer's rt_dump. Each color target of a pass that ends is drawn to
   RGBA16F at up to 960 pixels wide and written as dir/<pass>_<slot>_<address>_<w>x<h>_f<format>.ppm. A float
   target is scaled so that its brightest pixels but one in 200 are white, then gamma encoded. index.txt names the
   passes. The pictures are the game's frame and stay local. This waits for the GPU at every pass. */
static struct {
    const char* dir;
    u64 at;
    u32 pass;
    FILE* index;
    id<MTLRenderPipelineState> pipeline;
} g_dump;
static float half_float(u16 h) {
    u32 e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? (m ? 0 : 65504.f) : ldexpf((float)(m | 1024), (int)e - 25);
    return (h & 0x8000) ? -v : v;
}
static int compare_float(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;
    return x < y ? -1 : x > y;
}
void mt_dump_frame(void) {
    if (!g_dump.dir) {
        g_dump.dir = getenv("SNX_MTL_RT_DUMP");
        if (!g_dump.dir) g_dump.dir = "";
        const char* at = getenv("SNX_MTL_RT_DUMP_AT");
        g_dump.at = at ? strtoull(at, NULL, 0) : 1500;
    }
    if (!g_dump.dir[0]) return;
    if (g_mtl.dump) {
        mt_end();
        if (g_dump.index) fclose(g_dump.index);
        g_dump.index = NULL;
        LOG("metal: %u passes of frame %llu written to %s\n", g_dump.pass, (unsigned long long)g_dump.at, g_dump.dir);
    }
    g_mtl.dump = g_mtl.frames == g_dump.at;
    if (g_mtl.dump) {
        char path[1100];
        snprintf(path, sizeof path, "%s/index.txt", g_dump.dir);
        g_dump.index = fopen(path, "w");
        g_dump.pass = 0;
    }
}
void mt_dump_pass(MtSurface* color[8], MtSurface* depth, u32 draws) {
    if (!g_dump.index) return;
    int dumping = g_mtl.dump;
    g_mtl.dump = 0; /* the passes below are not the game's */
    LOG("mtdump: pass %u ends\n", g_dump.pass);
    fprintf(g_dump.index, "pass %u: %u draws", g_dump.pass, draws);
    if (depth && depth->texture && depth->type == MTLTextureType2D) {
        u32 w = depth->width, h = depth->height, pitch = w * 4;
        id<MTLBuffer> buffer = [g_mtl.device newBufferWithLength:(u64)pitch * h options:MTLResourceStorageModeShared];
        id<MTLBlitCommandEncoder> b = [mt_command() blitCommandEncoder];
        [b copyFromTexture:depth->texture
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(w, h, 1)
                            toBuffer:buffer
                   destinationOffset:0
              destinationBytesPerRow:pitch
            destinationBytesPerImage:(u64)pitch * h
                             options:depth->format.stencil ? MTLBlitOptionDepthFromDepthStencil : MTLBlitOptionNone];
        [b endEncoding];
        mt_why(MT_WHY_READ);
        mt_finish();
        const float* z = buffer.contents;
        float lo = 2, hi = -1;
        double sum = 0;
        u64 ones = 0, zeros = 0, n = (u64)w * h;
        for (u64 i = 0; i < n; i++) {
            if (z[i] < lo) lo = z[i];
            if (z[i] > hi) hi = z[i];
            sum += z[i];
            ones += z[i] >= 1;
            zeros += z[i] <= 0;
        }
        fprintf(g_dump.index, ", depth %llx %ux%u format %x pixel %u (range %g..%g, mean %g, %.1f%% one, %.1f%% zero)",
                (unsigned long long)depth->address, w, h, depth->key, (u32)depth->format.pixel, (double)lo, (double)hi,
                sum / (double)n, 100.0 * (double)ones / (double)n, 100.0 * (double)zeros / (double)n);
        [buffer release];
    }
    for (u32 slot = 0; slot < 8; slot++) {
        MtSurface* s = color[slot];
        if (!s || !s->texture) continue;
        fprintf(g_dump.index, ", color %u %llx %ux%u format %x", slot, (unsigned long long)s->address, s->width,
                s->height, s->key);
        if (s->format.integer || s->type != MTLTextureType2D) continue;
        u32 w = s->width > 960 ? 960 : s->width, h = (u32)((u64)s->height * w / s->width);
        if (!h) h = 1;
        if (!g_dump.pipeline) {
            MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor alloc] init];
            d.vertexFunction = [g_mtl.utility newFunctionWithName:@"screen_vertex"];
            d.fragmentFunction = [g_mtl.utility newFunctionWithName:@"screen_fragment"];
            d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
            NSError* error = nil;
            g_dump.pipeline = [g_mtl.device newRenderPipelineStateWithDescriptor:d error:&error];
            [d.vertexFunction release];
            [d.fragmentFunction release];
            [d release];
            if (!g_dump.pipeline) fatal("Metal pass dump pipeline: %s", error.localizedDescription.UTF8String);
        }
        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                      width:w
                                                                                     height:h
                                                                                  mipmapped:NO];
        td.storageMode = MTLStorageModePrivate;
        td.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> picture = [g_mtl.device newTextureWithDescriptor:td];
        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = picture;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [mt_command() renderCommandEncoderWithDescriptor:pass];
        struct {
            float uv[4];
            u32 transform, pad[3];
        } params = {{0, 0, 1, 1}, 0};
        [e setRenderPipelineState:g_dump.pipeline];
        [e setFragmentTexture:s->texture atIndex:0];
        [e setVertexBytes:&params length:sizeof params atIndex:0];
        [e setViewport:(MTLViewport){0, 0, w, h, 0, 1}];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
        u32 pitch = (w * 8 + 255) & ~255u;
        id<MTLBuffer> buffer = [g_mtl.device newBufferWithLength:(u64)pitch * h options:MTLResourceStorageModeShared];
        id<MTLBlitCommandEncoder> b = [mt_command() blitCommandEncoder];
        [b copyFromTexture:picture
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(w, h, 1)
                            toBuffer:buffer
                   destinationOffset:0
              destinationBytesPerRow:pitch
            destinationBytesPerImage:(u64)pitch * h];
        [b endEncoding];
        mt_why(MT_WHY_READ);
        mt_finish();
        const u8* px = buffer.contents;
        u64 n = (u64)w * h;
        float* values = malloc(n * 3 * sizeof *values);
        float* sorted = malloc(n * sizeof *sorted);
        float lo = 1e30f, hi = -1e30f;
        for (u64 i = 0; i < n; i++) {
            const u8* p = px + (i / w) * pitch + (i % w) * 8;
            float m = 0;
            for (u32 c = 0; c < 3; c++) {
                float v = half_float((u16)(p[2 * c] | p[2 * c + 1] << 8));
                values[3 * i + c] = v;
                if (v > m) m = v;
                if (v < lo) lo = v;
                if (v > hi) hi = v;
            }
            sorted[i] = m;
        }
        qsort(sorted, n, sizeof *sorted, compare_float);
        float white = sorted[n - 1 - n / 200];
        int is_float = s->format.bpp > 4 || s->key == 0xc0 || s->key == 0xca || s->key == 0xe0 || s->key == 0xcb;
        float scale = is_float && white > 0 ? 1 / white : 1;
        char path[1100];
        snprintf(path, sizeof path, "%s/%03u_%u_%llx_%ux%u_f%x.ppm", g_dump.dir, g_dump.pass, slot,
                 (unsigned long long)s->address, s->width, s->height, s->key);
        FILE* f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%u %u\n255\n", w, h);
            for (u64 i = 0; i < n * 3; i++) {
                float v = values[i] * scale;
                v = v < 0 ? 0 : v > 1 ? 1 : v;
                if (is_float) v = powf(v, 1 / 2.2f);
                fputc((int)(v * 255 + .5f), f);
            }
            fclose(f);
        }
        fprintf(g_dump.index, " (range %g..%g, scale %g)", (double)lo, (double)hi, (double)scale);
        free(values);
        free(sorted);
        [buffer release];
        [picture release];
    }
    fprintf(g_dump.index, "\n");
    g_dump.pass++;
    g_mtl.dump = dumping;
}
/* The game is about to read [cpu, cpu + size) of its own memory, after its fence. A target that the GPU drew holds
   the pixels: they are written back first. One game decodes its irradiance texture this way, on the CPU, into the
   light constants of every material. Without this its scenes had no ambient light. */
static void rt_cpu_read(u64 cpu, u64 size) {
    MTL_SCOPE {
        mt_lock();
        static u32 calls;
        if (calls++ < 6) {
            LOG("metal: rt_cpu_read %llx, %llu bytes\n", (unsigned long long)cpu, (unsigned long long)size);
            for (u32 i = 0; i < MTL_SURFACES; i++) {
                MtSurface* s = &g_mtl.surfaces[i];
                u8* host = s->texture && !s->cpu ? gmem_host(s->address, 1) : NULL;
                u64 at = host ? (u64)(host - g_mem) : ~0ull;
                if (host && at + (64u << 20) > cpu && at < cpu + (1u << 20) && (s->target || at <= cpu))
                    LOG("metal:   near: gva %llx cpu %llx %ux%ux%u layers %u levels %u key %x %s dirty %d size %llu\n",
                        (unsigned long long)s->address, (unsigned long long)at, s->width, s->height, s->depth, s->layers,
                        s->levels, s->key, s->target ? "target" : "texture", s->dirty, (unsigned long long)s->size);
            }
        }
        for (u32 i = 0; i < MTL_SURFACES; i++) {
            MtSurface* s = &g_mtl.surfaces[i];
            if (!s->texture || s->cpu || !s->dirty) continue;
            u8* host = gmem_host(s->address, s->size);
            u64 at = host ? (u64)(host - g_mem) : ~0ull;
            if (!host || cpu >= at + s->size || at >= cpu + size) continue;
            LOG_LIMIT(8, "metal: the game reads target %llx (%ux%u, format %x, %llu bytes) on the CPU: written back\n",
                      (unsigned long long)s->address, s->width, s->height, s->key, (unsigned long long)s->size);
            MT_NOTE("rt_cpu_read");
            mt_why(MT_WHY_READ);
            mt_surface_flush(s);
        }
        mt_unlock();
    }
}
static void rt_reload(u64 a) {
    MTL_SCOPE {
        mt_lock();
        MtSurface* s = mt_surface_find(a, 0);
        MT_TRACE("rt_reload %llx%s\n", (unsigned long long)a, s ? "" : " (no surface)");
        MT_NOTE("rt_reload");
        if (s) mt_surface_upload(s, NULL);
        mt_unlock();
    }
}
static void flush_targets(void) {
    MTL_SCOPE {
        mt_lock();
        for (u32 i = 0; i < MTL_SURFACES; i++)
            if (g_mtl.surfaces[i].dirty) {
                MT_NOTE("flush_targets");
                mt_surface_flush(&g_mtl.surfaces[i]);
            }
        mt_finish();
        mt_unlock();
    }
}
static void reset(void) {
    MTL_SCOPE {
        mt_lock();
        mt_release_drain();
        mt_feedback_forget();
        mt_surface_forget();
        mt_kept_forget();
        mt_render_forget();
        mt_shader_forget();
        mt_query_forget();
        mt_unlock();
    }
}
static void samples_reset(u32 owner) {
    MTL_SCOPE {
        mt_lock();
        mt_query_reset(owner);
        mt_unlock();
    }
}
static void samples_enable(u32 owner, int on) {
    MTL_SCOPE {
        mt_lock();
        mt_query_enable(owner, on);
        mt_unlock();
    }
}
static int samples_report(u32 owner, u64 address, u32 length, u64 ticks) {
    MTL_SCOPE {
        mt_lock();
        int r = mt_query_report(owner, address, length, ticks);
        mt_unlock();
        return r;
    }
}
static void changed(
    void) { /* CPU submissions must invalidate guest-backed textures, including writes without GPU generation marks. */
    __atomic_add_fetch(&g_mtl.memory_epoch, 1, __ATOMIC_RELEASE);
}
static id<MTLRenderPipelineState> screen(MTLPixelFormat format) {
    u32 index = format == MTLPixelFormatBGRA8Unorm ? 0 : 1;
    if (!screen_pipeline[index]) {
        MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor alloc] init];
        d.vertexFunction = [g_mtl.utility newFunctionWithName:@"screen_vertex"];
        d.fragmentFunction = [g_mtl.utility newFunctionWithName:@"screen_fragment"];
        d.colorAttachments[0].pixelFormat = format;
        NSError* error = nil;
        screen_pipeline[index] = [g_mtl.device newRenderPipelineStateWithDescriptor:d error:&error];
        [d.vertexFunction release];
        [d.fragmentFunction release];
        [d release];
        if (!screen_pipeline[index]) fatal("Metal presentation pipeline: %s", error.localizedDescription.UTF8String);
    }
    return screen_pipeline[index];
}
static void show(id<MTLTexture> dest, int overlay) {
    mt_end();
    if (g_mtl.last) mt_surface_settle(g_mtl.last);
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = dest;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    id<MTLRenderCommandEncoder> e = [mt_command() renderCommandEncoderWithDescriptor:pass];
    MtSurface* src = g_mtl.last;
    if (src) {
        [e setRenderPipelineState:screen(dest.pixelFormat)];
        [e setFragmentTexture:src->texture atIndex:0];
        struct {
            float uv[4];
            u32 transform, pad[3];
        } params = {{(float)g_mtl.last_crop[0] / src->width, (float)g_mtl.last_crop[1] / src->height,
                     (float)g_mtl.last_crop[2] / src->width, (float)g_mtl.last_crop[3] / src->height},
                    g_mtl.last_transform};
        if (src->cpu && src->key == 2) params.transform |= 256;
        if (src->format.pixel == MTLPixelFormatRGBA8Unorm_sRGB || src->format.pixel == MTLPixelFormatBGRA8Unorm_sRGB)
            params.transform |= 512;
        [e setVertexBytes:&params length:sizeof params atIndex:0];
        float sw = g_mtl.last_crop[2], sh = g_mtl.last_crop[3];
        if (g_mtl.last_transform & 4) {
            float t = sw;
            sw = sh;
            sh = t;
        }
        double width = dest.width, height = dest.height;
        if (overlay && !inkypaint_display_fill()) {
            double scale = fmin(width / sw, height / sh);
            width = sw * scale;
            height = sh * scale;
        }
        [e setViewport:(MTLViewport){(dest.width - width) * .5, (dest.height - height) * .5, width, height, 0, 1}];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    if (overlay) mt_ui(e, dest.width, dest.height);
    [e endEncoding];
}
static void present(u64 cpu, u32 w, u32 h, u32 pitch, u32 layout, u32 bh, u32 fmt, const i32 crop[4], u32 transform,
                    u64 released, u64 period, u32 syncpt) {
    MTL_SCOPE {
        (void)released;
        (void)period;
        mt_lock();
        mt_end();
        g_mtl.bind_epoch++;
        if (w && h) {
            g_mtl.last = mt_frame(cpu, w, h, pitch, layout, bh, fmt);
            u32 x0 = 0, y0 = 0, x1 = w, y1 = h;
            if (crop[0] >= 0 && crop[1] >= 0 && crop[2] > crop[0] && crop[3] > crop[1]) {
                x0 = crop[0] < w ? (u32)crop[0] : 0;
                y0 = crop[1] < h ? (u32)crop[1] : 0;
                x1 = crop[2] < (i32)w ? (u32)crop[2] : w;
                y1 = crop[3] < (i32)h ? (u32)crop[3] : h;
            }
            g_mtl.last_crop[0] = x0;
            g_mtl.last_crop[1] = y0;
            g_mtl.last_crop[2] = x1 - x0;
            g_mtl.last_crop[3] = y1 - y0;
            g_mtl.last_transform = transform;
        }
        id<CAMetalDrawable> drawable = nil;
        if (g_mtl.layer && backend_window_shown()) {
            int width, height;
            backend_window_size(&width, &height);
            if (width > 0 && height > 0) {
                g_mtl.layer.drawableSize = CGSizeMake(width, height);
                drawable = [g_mtl.layer nextDrawable];
            }
        }
        if (drawable) {
            show(drawable.texture, 1);
            [mt_command() presentDrawable:drawable];
        }
        /* The VI syncpoint means displayed: it is released when the GPU has completed the frame's commands. The
           GPU thread does not wait for that. */
        if (syncpt) mt_release(0, NULL, 0, syncpt);
        mt_why(MT_WHY_PRESENT);
        mt_release_gate();
        mt_why(MT_WHY_PRESENT);
        mt_submit(0);
        mt_frame_end();
        g_mtl.frames++;
        mt_dump_frame();
        MT_TRACE("present %llu: %llx %ux%u format %u, syncpt %u\n", (unsigned long long)g_mtl.frames,
                 (unsigned long long)cpu, w, h, fmt, syncpt);
        static u64 frame_serial;
        if (g_mtl.trace) mt_surface_census(frame_serial);
        frame_serial = g_mtl.serial;
        g_mtl.trace = g_mtl.frames >= g_mtl.trace_first && g_mtl.frames < g_mtl.trace_first + g_mtl.trace_count;
        __atomic_store_n(&last_shown, plat_ns(), __ATOMIC_RELAXED);
        if (!(g_mtl.frames % 120))
            LOG("metal: frames %llu, native allocation %llu MiB (peak %llu), surfaces %llu/%llu MiB, submissions %llu, waits %llu\n",
                (unsigned long long)g_mtl.frames, (unsigned long long)(g_mtl.device.currentAllocatedSize >> 20),
                (unsigned long long)(g_mtl.peak_allocation >> 20), (unsigned long long)(g_mtl.surface_bytes >> 20),
                (unsigned long long)(g_mtl.budget >> 20), (unsigned long long)g_mtl.submits,
                (unsigned long long)g_mtl.waits);
        if (!(g_mtl.frames % 120)) mt_stat_report();
        mt_unlock();
    }
}
static int read_frame(u8* pixels, u32 w, u32 h) {
    if (!g_mtl.last || !w || !h) return -1;
    mt_end();
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:w
                                                                                 height:h
                                                                              mipmapped:NO];
    td.storageMode = MTLStorageModePrivate;
    td.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> texture = [g_mtl.device newTextureWithDescriptor:td];
    show(texture, 0);
    u32 pitch = (w * 4 + 255) & ~255u;
    MtBuffer dst = mt_upload((u64)pitch * h, 256);
    [dst.buffer retain];
    id<MTLBlitCommandEncoder> e = [mt_command() blitCommandEncoder];
    [e copyFromTexture:texture
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(w, h, 1)
                        toBuffer:dst.buffer
               destinationOffset:dst.offset
          destinationBytesPerRow:pitch
        destinationBytesPerImage:(u64)pitch * h];
    [e endEncoding];
    mt_why(MT_WHY_READ);
    mt_finish();
    for (u32 y = 0; y < h; y++) memcpy(pixels + (u64)y * w * 4, dst.bytes + (u64)y * pitch, w * 4);
    [dst.buffer release];
    [texture release];
    return 0;
}
static int thumbnail(u8* pixels, u32 w, u32 h) {
    MTL_SCOPE {
        mt_lock();
        int r = read_frame(pixels, w, h);
        mt_unlock();
        return r;
    }
}
static u64 screenshot(const char* path) {
    MTL_SCOPE {
        u64 hash = 1469598103934665603ull;
        mt_lock();
        u32 w = g_mtl.last_crop[2], h = g_mtl.last_crop[3];
        if (g_mtl.last_transform & 4) {
            u32 t = w;
            w = h;
            h = t;
        }
        if (w && h && g_mtl.last) {
            u8* p = malloc((u64)w * h * 4);
            if (p && read_frame(p, w, h) == 0) {
                for (u64 i = 0; i < (u64)w * h; i++) hash = (hash ^ snx_ld_le32(p + 4 * i)) * 1099511628211ull;
                if (path) {
                    char filename[1100];
                    snprintf(filename, sizeof filename, "%s.ppm", path);
                    FILE* f = fopen(filename, "wb");
                    if (f) {
                        fprintf(f, "P6\n%u %u\n255\n", w, h);
                        for (u64 i = 0; i < (u64)w * h; i++) fwrite(p + 4 * i, 1, 3, f);
                        fclose(f);
                    }
                }
            }
            free(p);
        }
        mt_unlock();
        return hash;
    }
}
static void refresh(void) {
    MTL_SCOPE {
        if (!g_mtl.layer || !backend_window_shown() ||
            plat_ns() - __atomic_load_n(&last_shown, __ATOMIC_RELAXED) < 250000000ull)
            return;
        if (pthread_mutex_trylock(&g_mtl.lock)) return;
        mt_end();
        id<CAMetalDrawable> d = [g_mtl.layer nextDrawable];
        if (d) {
            show(d.texture, 1);
            [mt_command() presentDrawable:d];
            mt_submit(0);
        }
        __atomic_store_n(&last_shown, plat_ns(), __ATOMIC_RELAXED);
        mt_unlock();
    }
}
static int release_window(void) {
    MTL_SCOPE {
        idle();
        mt_lock();
        [g_mtl.layer release];
        g_mtl.layer = nil;
        mt_unlock();
        return 1;
    }
}
static void prepare(RendererPrepare* p) {
    memset(p, 0, sizeof *p);
    p->loaded = p->done = 1;
}
static void unsupported_texture(const DsState* ds, const DrawTexture* t) {
    (void)ds;
    (void)t;
    fatal("Metal DRAW_TEXTURE needs a rectangle pipeline");
}
static int unsupported_vic(const VicJob* j) {
    (void)j;
    fatal("Metal VIC composition is not implemented");
    return 0;
}
static int unsupported_video(const NvdecPic* p) {
    (void)p;
    fatal("Metal NVDEC surface upload is not implemented");
    return 0;
}
static int dma(const GpuDmaOp* o) {
    MTL_SCOPE {
        mt_lock();
        int result = mt_dma(o);
        mt_unlock();
        return result;
    }
}
static int unsupported_blit(const GpuBlit* b) {
    (void)b;
    fatal("Metal memory blit is not implemented");
    return 0;
}
static void stall(void) {
    WARN("metal: %llu submissions, %llu waits, %llu MiB allocated, %llu MiB surfaces\n",
         (unsigned long long)g_mtl.submits, (unsigned long long)g_mtl.waits,
         (unsigned long long)(g_mtl.device.currentAllocatedSize >> 20),
         (unsigned long long)(g_mtl.surface_bytes >> 20));
}
const Renderer metal_renderer = {.name = "Metal",
                                 .start = start,
                                 .start_failure = start_failure,
                                 .draw = draw,
                                 .clear = clear,
                                 .dispatch = dispatch,
                                 .mem_may_have_changed = changed,
                                 .method_barrier = barrier,
                                 .draw_texture = unsupported_texture,
                                 .vic_compose = unsupported_vic,
                                 .nvdec_write = unsupported_video,
                                 .dma_copy = dma,
                                 .blit_mem = unsupported_blit,
                                 .samples_reset = samples_reset,
                                 .samples_enable = samples_enable,
                                 .samples_report = samples_report,
                                 .mem_pending = mt_mem_pending,
                                 .cs_mem_need = mem_need,
                                 .gfx_mem_need = mem_need,
                                 .release_need = release_need,
                                 .release_read = mt_release_read,
                                 .before_syncwait = idle,
                                 .idle = idle,
                                 .stream_end = stream_end,
                                 .stream_incr = stream_incr,
                                 .release_write = release_write,
                                 .rt_cpu_read = rt_cpu_read,
                                 .rt_flush = rt_flush,
                                 .rt_reload = rt_reload,
                                 .flush_targets = flush_targets,
                                 .reset = reset,
                                 .present_buffer = present,
                                 .screenshot = screenshot,
                                 .thumbnail = thumbnail,
                                 .refresh = refresh,
                                 .release_window = release_window,
                                 .prepare = prepare,
                                 .report_stall = stall};
