/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Native GPU integration: no MoltenVK, no game data, exact readback checks. */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/options.h"
#include "nx/gpu/texture/blocklinear.h"
#include "nx/runtime/platform/backend.h"
#include "nx/hle/services/nvdrv.h"
#include "nx/memory/mem.h"
#include "spirv_emitter_fixture.h"
#include <mach-o/dyld.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <unistd.h>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "metal_headless:%d: %s\n", __LINE__, #x);                                                  \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)
static int check_compute(void) {
    size_t n;
    u32* spv = snx_test_spirv_compute(&n);
    id<MTLFunction> fn = mt_function(spv, n, ST_CS, 1);
    free(spv);
    CHECK(fn);
    NSError* error = nil;
    id<MTLComputePipelineState> pipe = [g_mtl.device newComputePipelineStateWithFunction:fn error:&error];
    CHECK(pipe);
    id<MTLArgumentEncoder> args = [fn newArgumentEncoderWithBufferIndex:0];
    CHECK(args);
    id<MTLBuffer> data = [g_mtl.device newBufferWithLength:256 options:MTLResourceStorageModeShared];
    id<MTLBuffer> table = [g_mtl.device newBufferWithLength:args.encodedLength options:MTLResourceStorageModeShared];
    memset(data.contents, 0, 256);
    [args setArgumentBuffer:table offset:0];
    [args setBuffer:data offset:0 atIndex:0];
    id<MTLComputeCommandEncoder> e = [mt_command() computeCommandEncoder];
    [e setComputePipelineState:pipe];
    [e setBuffer:table offset:0 atIndex:0];
    [e useResource:data usage:MTLResourceUsageWrite];
    [e dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [e endEncoding];
    mt_finish();
    CHECK(*(u32*)data.contents == 42);
    [table release];
    [data release];
    [args release];
    [pipe release];
    [fn release];
    return 0;
}
/* An argument slice from a reused page must survive a mid-setup batch submission. */
static int check_upload_lifetime(void) {
    mt_finish();
    @autoreleasepool {
        MtBuffer seed = mt_upload(16, 256);
        memset(seed.bytes, 0, 16);
    }
    @autoreleasepool {
        MtBuffer argument = mt_upload(16, 256);
        *(u32*)argument.bytes = 0x1234abcd;
        for (u32 i = 0; i < 4; i++) mt_upload(8u << 20, 256);
        mt_finish();
        id<MTLBuffer> result = [g_mtl.device newBufferWithLength:256 options:MTLResourceStorageModeShared];
        id<MTLBlitCommandEncoder> e = [mt_command() blitCommandEncoder];
        [e copyFromBuffer:argument.buffer sourceOffset:argument.offset toBuffer:result destinationOffset:0 size:4];
        [e endEncoding];
        mt_finish();
        CHECK(*(u32*)result.contents == 0x1234abcd);
        [result release];
    }
    return 0;
}
static int check_indices(void) {
    for (u32 bytes = 1; bytes <= 4; bytes *= 2)
        for (u32 restart = 0; restart < 2; restart++) {
            MtBuffer src = mt_upload(256, 256);
            u32 values[] = {1, 3, 255, 7};
            for (u32 i = 0; i < 4; i++) memcpy(src.bytes + i * bytes, &values[i], bytes);
            MtBuffer dst = mt_indices(src, 4, bytes, restart, 255);
            [dst.buffer retain];
            mt_finish();
            for (u32 i = 0; i < 4; i++) CHECK(((u32*)dst.bytes)[i] == (restart && i == 2 ? ~0u : values[i]));
            [dst.buffer release];
        }
    return 0;
}
static int check_layout(void) {
    for (u32 switch2 = 0; switch2 < 2; switch2++)
        for (u32 bh = 0; bh < 4; bh++)
            for (u32 bd = 0; bd < 2; bd++) {
                @autoreleasepool {
                    const u32 wb = 131, h = 19, d = 3, pitch = 256;
                    u64 size =
                        bl_gobs_x(wb) * bl_block_rows(h, bh) * bl_block_size(bh, bd) * ((d + (1u << bd) - 1) >> bd);
                    g_gob_native = switch2;
                    MtBuffer src = mt_upload((u64)pitch * h * d, 256), tiled = mt_upload(size, 256),
                             back = mt_upload((u64)pitch * h * d, 256);
                    memset(src.bytes, 0x38, (u64)pitch * h * d);
                    memset(tiled.bytes, 0xa5, size);
                    memset(back.bytes, 0x5a, (u64)pitch * h * d);
                    for (u32 z = 0; z < d; z++)
                        for (u32 y = 0; y < h; y++)
                            for (u32 x = 0; x < wb; x++)
                                src.bytes[(z * h + y) * pitch + x] = (u8)(x * 7 + y * 11 + z * 23);
                    [src.buffer retain];
                    [tiled.buffer retain];
                    [back.buffer retain];
                    mt_layout(src, tiled, wb, h, d, pitch, bh, bd, 0, 1);
                    mt_layout(tiled, back, wb, h, d, pitch, bh, bd, 0, 0);
                    mt_finish();
                    for (u32 z = 0; z < d; z++)
                        for (u32 y = 0; y < h; y++)
                            for (u32 x = 0; x < wb; x++) {
                                u64 at = bl_offset(x, y, z, wb, h, bh, bd);
                                CHECK(tiled.bytes[at] == src.bytes[(z * h + y) * pitch + x]);
                                CHECK(back.bytes[(z * h + y) * pitch + x] == src.bytes[(z * h + y) * pitch + x]);
                            }
                    for (u32 y = 0; y < h * d; y++)
                        for (u32 x = wb; x < pitch; x++) CHECK(back.bytes[y * pitch + x] == 0x5a);
                    [src.buffer release];
                    [tiled.buffer release];
                    [back.buffer release];
                }
            }
    g_gob_native = 0;
    return 0;
}
static void program(u64 address, const u64* ops, u32 count, int fragment) {
    u64 code[64] = {0};
    u32 at = fragment == 2 ? 0 : 10;
    if (fragment == 1) {
        code[3] = 0xff;
        code[9] = 15;
    }
    for (u32 i = 0; i < count; i++) {
        if (!(i % 3)) code[at++] = 0x001f8000fc0007e0ull;
        code[at++] = ops[i];
    }
    gmem_write(address, code, sizeof code);
}
static int check_draw(void) {
    const u64 base = 0x200000000ull, cpu = HEAP_BASE + 0x20000;
    gmmu_map(base, cpu, 0x40000);
    const u64 vertex[] = {0xefd9ff800807ff00ull, 0xeff1ff800707ff00ull, 0xefd9ff800907ff00ull, 0xeff1ff800807ff00ull,
                          0xe30000000007000full};
    u64 fragment[5];
    for (u32 i = 0; i < 4; i++) fragment[i] = 0xe000000000070000ull | (0x20ull + i) << 30 | i;
    fragment[4] = 0xe30000000007000full;
    program(base, vertex, 5, 0);
    program(base + 0x1000, fragment, 5, 1);
    const float positions[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    const float colors[] = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1};
    gmem_write(base + 0x2000, positions, sizeof positions);
    gmem_write(base + 0x3000, colors, sizeof colors);
    DsState ds = {0};
    ds.owner = 1;
    ds.prog.on = (1u << 1) | (1u << 5);
    ds.prog.code[1] = base;
    ds.prog.code[5] = base + 0x1000;
    ds.tgt.count = 1;
    ds.tgt.color[0] = (DsSurf){.gva = base + 0x10000, .width = 32, .height = 16, .format = 0xd5};
    /* An unused bound stream is neither fetched nor subject to the upload-range limit. */
    ds.vfmt.stream_on = 3 | (1u << 7);
    ds.vbuf.addr[7] = base + 0x800000;
    ds.vbuf.size[7] = 9u << 20;
    for (u32 i = 0; i < 2; i++) {
        ds.vfmt.stream[i] = i;
        ds.vfmt.size[i] = 1;
        ds.vfmt.type[i] = 7;
        ds.vfmt.stride[i] = 16;
        ds.vbuf.addr[i] = base + 0x2000 + i * 0x1000;
        ds.vbuf.size[i] = 48;
    }
    ds.vp.transform_on = 1;
    ds.vp.scale[0][0] = 16;
    ds.vp.scale[0][1] = 8;
    ds.vp.scale[0][2] = .5;
    ds.vp.translate[0][0] = 16;
    ds.vp.translate[0][1] = 8;
    ds.vp.translate[0][2] = .5;
    ds.vp.z_far[0] = 1;
    ds.dyn.depth_mode = 1;
    ds.blend.mask[0] = 15;
    ds.rkey.sample_mask = ~0u;
    DrawCall call = {.topology = 4, .count = 3, .instances = 1};
    DrawOwner owner = {0};
    g_renderer->samples_reset(ds.owner);
    g_renderer->samples_enable(ds.owner, 1);
    g_renderer->draw(&ds, &call, &owner);
    CHECK(g_renderer->samples_report(ds.owner, base + 0x4000, 16, 0x123456));
    CHECK(gmem_r32(base + 0x4000) == 32 * 16 && gmem_r32(base + 0x4008) == 0x123456);
    g_renderer->samples_enable(ds.owner, 0);
    /* Index conversion, a render pass and small floating-point/depth readbacks share a command sequence. */
    DsState indexed = ds;
    indexed.tgt.color[0] = (DsSurf){.gva = base + 0x20000, .width = 32, .height = 32, .format = 0xca};
    indexed.tgt.depth = (DsSurf){.gva = base + 0x30000, .width = 64, .height = 64, .format = 0x13};
    indexed.dyn.depth_test = indexed.dyn.depth_write = 1;
    indexed.dyn.depth_cmp = DS_CMP_ALWAYS;
    indexed.index.addr = base + 0x7000;
    const u8 triangle_indices[] = {0, 1, 2};
    gmem_write(indexed.index.addr, triangle_indices, 3);
    DrawCall indexed_call = call;
    indexed_call.indexed = 1;
    DrawClear indexed_clear = {.aspects = 1, .color_mask = 15, .depth = .25};
    for (u32 round = 0; round < 16; round++) {
        g_renderer->clear(&indexed, &indexed_clear, &owner);
        g_renderer->draw(&indexed, &indexed_call, &owner);
        g_renderer->rt_flush(base + 0x20000);
        g_renderer->rt_flush(base + 0x30000);
        u64 c = bl_offset(8, 1, 0, 32 * 8, 32, 0, 0), z = bl_offset(2, 1, 0, 64 * 2, 64, 0, 0);
        CHECK(snx_ld_le64(GP(cpu + 0x20000 + c)) == 0x3c0000003c000000ull);
        CHECK(snx_ld_le16(GP(cpu + 0x30000 + z)) == 0x8000);
    }

    const i32 full[] = {0, 0, 0, 0};
    g_renderer->present_buffer(cpu + 0x10000, 32, 16, 128, 3, 0, 1, full, 0, 0, 0, 0);
    u8 pixels[32 * 16 * 4];
    CHECK(!g_renderer->thumbnail(pixels, 32, 16));
    for (u32 i = 0; i < 32 * 16; i++)
        if (snx_ld_le32(pixels + 4 * i) != 0xff00ff00) {
            fprintf(stderr, "draw pixel %u: %08x (center %08x)\n", i, snx_ld_le32(pixels + 4 * i),
                    snx_ld_le32(pixels + (8 * 32 + 16) * 4));
            return 1;
        }
    /* Channel masks use opposite bit orders in Maxwell and Metal. */
    float red_colors[12] = {1, 0, 0, .5, 1, 0, 0, .5, 1, 0, 0, .5};
    gmem_write(base + 0x3000, red_colors, sizeof red_colors);
    DrawClear clear = {.color_mask = 15};
    float blue[] = {0, 0, 1, 1};
    memcpy(clear.color, blue, 16);
    g_renderer->clear(&ds, &clear, &owner);
    ds.blend.mask[0] = 1;
    g_renderer->draw(&ds, &call, &owner);
    g_renderer->present_buffer(cpu + 0x10000, 32, 16, 128, 3, 0, 1, full, 0, 0, 0, 0);
    CHECK(!g_renderer->thumbnail(pixels, 32, 16));
    CHECK(snx_ld_le32(pixels + (8 * 32 + 16) * 4) == 0xffff00ff);
    /* Scissored, red-only clear preserves blue and alpha outside/inside its rectangle. */
    g_renderer->clear(&ds, &clear, &owner);
    DrawClear partial = {.color_mask = 1, .scissored = 1};
    float red[] = {1, 0, 0, 0};
    memcpy(partial.color, red, 16);
    ds.vp.scissor_on = 1;
    ds.vp.scissor_x[0] = 4 | (20u << 16);
    ds.vp.scissor_y[0] = 3 | (11u << 16);
    g_renderer->clear(&ds, &partial, &owner);
    g_renderer->present_buffer(cpu + 0x10000, 32, 16, 128, 3, 0, 1, full, 0, 0, 0, 0);
    CHECK(!g_renderer->thumbnail(pixels, 32, 16));
    for (u32 y = 0; y < 16; y++)
        for (u32 x = 0; x < 32; x++)
            CHECK(snx_ld_le32(pixels + (y * 32 + x) * 4) ==
                  ((x >= 4 && x < 20 && y >= 3 && y < 11) ? 0xffff00ff : 0xffff0000));
    ds.vp.scissor_on = 0;
    const float triangle[] = {-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1};
    gmem_write(base + 0x2000, triangle, sizeof triangle);
    gmem_write(base + 0x3000, colors, sizeof colors);
    ds.blend.mask[0] = 15;
    ds.dyn.clip_height = 16;
    for (u32 lower = 0; lower < 2; lower++)
        for (u32 negative = 0; negative < 2; negative++)
            for (u32 swizzle = 0; swizzle < 2; swizzle++) {
                ds.dyn.window_origin = lower ? DS_ORIGIN_LOWER_LEFT : 0;
                ds.dyn.cull = DS_CULL_BACK;
                ds.dyn.front_cw = 1 ^ lower ^ negative ^ swizzle;
                ds.vp.scale[0][1] = negative ? -8 : 8;
                ds.vp.swizzle[0] = (swizzle ? 3 : 2) << 4;
                ds.vp.translate[0][1] = (lower && negative) ? -24 : 8;
                g_renderer->clear(&ds, &clear, &owner);
                g_renderer->draw(&ds, &call, &owner);
                g_renderer->present_buffer(cpu + 0x10000, 32, 16, 128, 3, 0, 1, full, 0, 0, 0, 0);
                CHECK(!g_renderer->thumbnail(pixels, 32, 16));
                int top = !(lower ^ negative ^ swizzle);
                if (snx_ld_le32(pixels + (2 * 32 + 16) * 4) != (top ? 0xff00ff00 : 0xffff0000))
                    fprintf(stderr, "viewport lower=%u negative=%u swizzle=%u: top %08x bottom %08x\n", lower, negative,
                            swizzle, snx_ld_le32(pixels + (2 * 32 + 16) * 4), snx_ld_le32(pixels + (13 * 32 + 16) * 4));
                CHECK(snx_ld_le32(pixels + (2 * 32 + 16) * 4) == (top ? 0xff00ff00 : 0xffff0000));
                CHECK(snx_ld_le32(pixels + (13 * 32 + 16) * 4) == (top ? 0xffff0000 : 0xff00ff00));
                ds.dyn.front_cw ^= 1;
                g_renderer->clear(&ds, &clear, &owner);
                g_renderer->draw(&ds, &call, &owner);
                g_renderer->present_buffer(cpu + 0x10000, 32, 16, 128, 3, 0, 1, full, 0, 0, 0, 0);
                CHECK(!g_renderer->thumbnail(pixels, 32, 16));
                CHECK(snx_ld_le32(pixels + (2 * 32 + 16) * 4) == 0xffff0000);
                CHECK(snx_ld_le32(pixels + (13 * 32 + 16) * 4) == 0xffff0000);
                ds.dyn.window_origin |= DS_ORIGIN_FLIP_Y;
                g_renderer->draw(&ds, &call, &owner);
                g_renderer->present_buffer(cpu + 0x10000, 32, 16, 128, 3, 0, 1, full, 0, 0, 0, 0);
                CHECK(!g_renderer->thumbnail(pixels, 32, 16));
                CHECK(snx_ld_le32(pixels + (2 * 32 + 16) * 4) == (top ? 0xff00ff00 : 0xffff0000));
            }
    ds.dyn.cull = DS_CULL_NONE;
    ds.dyn.front_cw = 0;
    /* Unfed attributes use the guest default (0,0,0,1); no depth attachment disables guest depth state. */
    gmem_write(base + 0x2000, positions, sizeof positions);
    ds.vfmt.constant = 2;
    ds.dyn.window_origin = 0;
    ds.dyn.depth_test = ds.dyn.depth_write = 1;
    ds.vp.scale[0][1] = 8;
    ds.vp.translate[0][1] = 8;
    ds.vp.swizzle[0] = 2 << 4;
    g_renderer->draw(&ds, &call, &owner);
    g_renderer->present_buffer(cpu + 0x10000, 32, 16, 128, 3, 0, 1, full, 0, 0, 0, 0);
    CHECK(!g_renderer->thumbnail(pixels, 32, 16));
    CHECK(snx_ld_le32(pixels + (8 * 32 + 16) * 4) == 0xff000000);
    /* Depth writes are disabled when the guest depth test is disabled, even if its write bit remains set. */
    ds.tgt.depth = (DsSurf){.gva = base + 0x18000, .width = 32, .height = 16, .format = 0x0a};
    DrawClear depth_clear = {.aspects = 1, .depth = .75};
    g_renderer->clear(&ds, &depth_clear, &owner);
    ds.dyn.depth_test = 0;
    ds.dyn.depth_write = 1;
    g_renderer->draw(&ds, &call, &owner);
    g_renderer->rt_flush(base + 0x18000);
    for (u32 y = 0; y < 16; y++)
        for (u32 x = 0; x < 32; x++)
            CHECK(snx_ld_le32(GP(cpu + 0x18000) + bl_offset(x * 4, y, 0, 128, 16, 0, 0)) == 0x3f400000);
    ds.tgt.depth = (DsSurf){0};
    /* Reset while a compilation is outstanding; late callbacks cannot restore obsolete cache entries. */
    g_settings.async_pipelines = 1;
    ds.blend.mask[0] = 2;
    u64 before = g_draws;
    g_renderer->draw(&ds, &call, &owner);
    CHECK(g_draws == before);
    g_renderer->reset();
    for (u32 i = 0; i < 5000 && g_draws == before; i++) {
        g_renderer->draw(&ds, &call, &owner);
        usleep(1000);
    }
    CHECK(g_draws > before);
    g_renderer->idle();
    g_settings.async_pipelines = 0;
    return 0;
}
static int check_dma(void) {
    const u64 base = 0x300000000ull, cpu = HEAP_BASE + 0x80000;
    gmmu_map(base, cpu, 0x40000);
    u8 input[4096];
    for (u32 i = 0; i < sizeof input; i++) input[i] = (u8)(i * 17 + 3);
    gmem_write(base, input, sizeof input);
    memset(GP(cpu + 0x10000), 0xa5, 0x10000);
    GpuDmaOp o = {.width = 31,
                  .lines = 9,
                  .line_in = 124,
                  .line_out = 124,
                  .src = {.addr = base, .pitch = 128},
                  .dst = {.addr = base + 0x10000, .bl = 1, .wb = 128, .h = 16, .bh = 1, .ox = 0, .oy = 2}};
    CHECK(g_renderer->dma_copy(&o));
    for (u32 y = 0; y < 9; y++)
        for (u32 x = 0; x < 124; x++)
            CHECK(GP(cpu + 0x10000)[bl_offset(x, y + 2, 0, 128, 16, 1, 0)] == input[y * 128 + x]);
    return 0;
}
static int check_color_depth_compare(void) {
    const u64 base = 0xd00000000ull;
    gmmu_map(base, HEAP_BASE + 0x300000, 0x10000);
    memset(GP(HEAP_BASE + 0x300000), 0, 0x10000);
    const u64 ops[] = {0xD800000000000000ull | (4ull << 53) | (1ull << 36) | (255ull << 28) | (1ull << 20) | 3,
                       0xe30000000007000full};
    program(base, ops, 2, 1);
    DsState ds = {0};
    ds.prog.code[5] = base;
    ds.bind.cb_addr[4][0] = base + 0x1000;
    ds.bind.cb_size[4][0] = 4096;
    ds.bind.tex_pool = base + 0x2000;
    ds.bind.smp_pool = base + 0x3000;
    u64 image = base + 0x4000;
    u32 tic[] = {8 | 2u << 7 | 2u << 19 | 3u << 22 | 4u << 25 | 5u << 28,
                 (u32)image,
                 (u32)(image >> 32) | 2u << 21,
                 1,
                 1u << 23,
                 1u << 31,
                 0,
                 0};
    gmem_write(ds.bind.tex_pool, tic, sizeof tic);
    u64 identity = 0;
    for (u32 function = 3; function <= 4; function++) {
        u32 tsc[8] = {1u << 9 | function << 10};
        gmem_write(ds.bind.smp_pool, tsc, sizeof tsc);
        MtShader* shader = mt_shader(&ds, NULL, ST_FS, ~0u, 0);
        CHECK(shader && shader->info.tex_dc_color_mask == 1 && shader->info.tex_dc_color_funcs == function);
        CHECK(shader->identity != identity);
        identity = shader->identity;
        MtBindings bindings = mt_bind(shader, &ds, NULL);
        CHECK(bindings.nsamplers == 1);
    }
    /* TEX.DC still compares when the TSC's compare-enable bit is clear: its default is LEQUAL. */
    tic[0] = 0x2f | 7u << 7;
    gmem_write(ds.bind.tex_pool, tic, sizeof tic);
    u32 tsc[8] = {0};
    gmem_write(ds.bind.smp_pool, tsc, sizeof tsc);
    float depth = .25;
    gmem_write(image, &depth, sizeof depth);
    MtShader* shader = mt_shader(&ds, NULL, ST_FS, ~0u, 0);
    CHECK(shader && !shader->info.tex_dc_color_mask);
    MtBindings bindings = mt_bind(shader, &ds, NULL);
    CHECK(bindings.nsamplers == 1);
    MtSurface* surface = mt_texture(tic);
    const char* code =
        "#include <metal_stdlib>\nusing namespace metal;"
        "kernel void probe(depth2d<float> tex [[texture(0)]],sampler s [[sampler(0)]],device float* out [[buffer(0)]]){"
        "out[0]=tex.sample_compare(s,float2(.5),.125,level(0));out[1]=tex.sample_compare(s,float2(.5),.5,level(0));}";
    NSError* error = nil;
    id<MTLLibrary> library = [g_mtl.device newLibraryWithSource:[NSString stringWithUTF8String:code]
                                                        options:nil
                                                          error:&error];
    CHECK(library);
    id<MTLFunction> function = [library newFunctionWithName:@"probe"];
    id<MTLComputePipelineState> pipeline = [g_mtl.device newComputePipelineStateWithFunction:function error:&error];
    CHECK(pipeline);
    MtBuffer out = mt_upload(256, 256);
    [out.buffer retain];
    id<MTLComputeCommandEncoder> encoder = [mt_command() computeCommandEncoder];
    [encoder setComputePipelineState:pipeline];
    [encoder setTexture:surface->texture atIndex:0];
    [encoder setSamplerState:bindings.samplers[0] atIndex:0];
    [encoder setBuffer:out.buffer offset:out.offset atIndex:0];
    [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [encoder endEncoding];
    mt_finish();
    CHECK(((float*)out.bytes)[0] == 1 && ((float*)out.bytes)[1] == 0);
    [out.buffer release];
    [pipeline release];
    [function release];
    [library release];
    return 0;
}
static int check_texture_views(void) {
    const u64 address = 0x600000000ull, cpu = HEAP_BASE + 0x180000;
    gmmu_map(address, cpu, 0x10000);
    const u8 color[] = {11, 37, 83, 191};
    memcpy(GP(cpu), color, 4);
    u32 tic[] = {8 | 2u << 7 | 2u << 19 | 3u << 22 | 4u << 25 | 5u << 28,
                 (u32)address,
                 (u32)(address >> 32) | 2u << 21,
                 1,
                 1u << 23,
                 1u << 31,
                 0,
                 0};
    MtSurface* surface = mt_texture(tic);
    const char* code =
        "#include <metal_stdlib>\nusing namespace metal;kernel void probe(texture2d<float,access::read> tex [[texture(0)]],device float4* out [[buffer(0)]]){out[0]=tex.read(uint2(0));}";
    NSError* error = nil;
    id<MTLLibrary> lib = [g_mtl.device newLibraryWithSource:[NSString stringWithUTF8String:code]
                                                    options:nil
                                                      error:&error];
    CHECK(lib);
    id<MTLFunction> fn = [lib newFunctionWithName:@"probe"];
    id<MTLComputePipelineState> pipeline = [g_mtl.device newComputePipelineStateWithFunction:fn error:&error];
    CHECK(pipeline);
    const u32 selectors[][4] = {{2, 3, 4, 5}, {4, 3, 2, 5}, {6, 0, 3, 2}, {5, 5, 5, 5}};
    const u8 expected[][4] = {{11, 37, 83, 191}, {83, 37, 11, 191}, {255, 0, 37, 11}, {191, 191, 191, 191}};
    for (u32 i = 0; i < 4; i++) {
        @autoreleasepool {
            tic[0] = (tic[0] & 0x7ffff) | selectors[i][0] << 19 | selectors[i][1] << 22 | selectors[i][2] << 25 |
                     selectors[i][3] << 28;
            u32 tsc[8] = {0};
            id<MTLTexture> view = mt_texture_view(surface, tic, tsc);
            MtBuffer out = mt_upload(256, 256);
            [out.buffer retain];
            id<MTLComputeCommandEncoder> e = [mt_command() computeCommandEncoder];
            [e setComputePipelineState:pipeline];
            [e setTexture:view atIndex:0];
            [e setBuffer:out.buffer offset:out.offset atIndex:0];
            [e dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
            [e endEncoding];
            mt_finish();
            for (u32 j = 0; j < 4; j++) CHECK(fabsf(((float*)out.bytes)[j] - expected[i][j] / 255.f) < .00001f);
            [out.buffer release];
        }
    }
    /* A framebuffer sampler sees a stable snapshot while later draws/clears update the attachment. */
    const u64 feedback_address = address + 0x2000;
    DsState ds = {0};
    DrawOwner owner = {0};
    ds.tgt.count = 1;
    ds.tgt.color[0] = (DsSurf){.gva = feedback_address, .width = 4, .height = 4, .format = 0xd5};
    u32 feedback_tic[] = {8 | 2u << 7 | 2u << 19 | 3u << 22 | 4u << 25 | 5u << 28,
                          (u32)feedback_address,
                          (u32)(feedback_address >> 32) | 3u << 21,
                          0,
                          3 | 1u << 23,
                          3,
                          0,
                          0},
        tsc[8] = {0};
    DrawClear clear = {.color_mask = 15};
    float red[] = {1, 0, 0, 1}, blue[] = {0, 0, 1, 1};
    memcpy(clear.color, red, 16);
    g_renderer->clear(&ds, &clear, &owner);
    surface = mt_texture(feedback_tic);
    id<MTLTexture> before = mt_sample_view(&ds, surface, feedback_tic, tsc);
    memcpy(clear.color, blue, 16);
    g_renderer->clear(&ds, &clear, &owner);
    id<MTLTexture> after = mt_sample_view(&ds, surface, feedback_tic, tsc);
    MtBuffer out = mt_upload(512, 256);
    [out.buffer retain];
    id<MTLComputeCommandEncoder> e = [mt_command() computeCommandEncoder];
    [e setComputePipelineState:pipeline];
    [e setTexture:before atIndex:0];
    [e setBuffer:out.buffer offset:out.offset atIndex:0];
    [e dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [e setTexture:after atIndex:0];
    [e setBuffer:out.buffer offset:out.offset + 256 atIndex:0];
    [e dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [e endEncoding];
    mt_finish();
    CHECK(!memcmp(out.bytes, red, 16) && !memcmp(out.bytes + 256, blue, 16));
    [out.buffer release];
    /* Depth attachments need the same isolation, including a clear deferred until the first use. */
    ds.tgt.count = 0;
    ds.tgt.depth = (DsSurf){.gva = feedback_address + 0x1000, .width = 4, .height = 4, .format = 0x0a};
    u32 depth_tic[] = {
        0x2f | 7u << 7, (u32)ds.tgt.depth.gva, (u32)(ds.tgt.depth.gva >> 32) | 3u << 21, 0, 3 | 1u << 23, 3, 0, 0};
    clear = (DrawClear){.aspects = 1, .depth = .25};
    g_renderer->clear(&ds, &clear, &owner);
    surface = mt_target(&ds.tgt.depth, 1);
    before = mt_sample_view(&ds, surface, depth_tic, tsc);
    clear.depth = .75;
    g_renderer->clear(&ds, &clear, &owner);
    after = mt_sample_view(&ds, surface, depth_tic, tsc);
    out = mt_upload(2048, 256);
    [out.buffer retain];
    id<MTLBlitCommandEncoder> blit = [mt_command() blitCommandEncoder];
    for (u32 i = 0; i < 2; i++)
        [blit copyFromTexture:i ? after : before
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(4, 4, 1)
                            toBuffer:out.buffer
                   destinationOffset:out.offset + i * 1024
              destinationBytesPerRow:256
            destinationBytesPerImage:1024];
    [blit endEncoding];
    mt_finish();
    CHECK(*(float*)out.bytes == .25 && *(float*)(out.bytes + 1024) == .75);
    [out.buffer release];
    /* Sampling a BGRA or sRGB target must use the GPU image, not stale guest backing. */
    for (u32 mode = 0; mode < 2; mode++) {
        u64 a = feedback_address + 0x2000 + mode * 0x1000;
        ds = (DsState){0};
        ds.tgt.count = 1;
        ds.tgt.color[0] = (DsSurf){.gva = a, .width = 4, .height = 4, .format = mode ? 0xd6 : 0xcf};
        clear = (DrawClear){.color_mask = 15};
        memcpy(clear.color, red, sizeof red);
        g_renderer->clear(&ds, &clear, &owner);
        MtSurface* target = mt_target(&ds.tgt.color[0], 0);
        feedback_tic[1] = (u32)a;
        feedback_tic[2] = (u32)(a >> 32) | 3u << 21;
        feedback_tic[0] = 8 | 2u << 7 | 2u << 19 | 3u << 22 | 4u << 25 | 5u << 28;
        surface = mt_texture(feedback_tic);
        CHECK(surface == target);
        before = mt_texture_view(surface, feedback_tic, tsc);
        out = mt_upload(256, 256);
        [out.buffer retain];
        e = [mt_command() computeCommandEncoder];
        [e setComputePipelineState:pipeline];
        [e setTexture:before atIndex:0];
        [e setBuffer:out.buffer offset:out.offset atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        [e endEncoding];
        mt_finish();
        /* TIC selectors address bytes: BGRA's first byte is blue. */
        const float* expected = mode ? red : blue;
        CHECK(!memcmp(out.bytes, expected, 16));
        [out.buffer release];
    }
    [pipeline release];
    [fn release];
    [lib release];
    return 0;
}
static int check_cubemap_alias(void) {
    const u64 base = 0x800000000ull, cpu = HEAP_BASE + 0x200000;
    gmmu_map(base, cpu, 0x10000);
    memset(GP(cpu), 0, 0x10000);
    u32 tic[] = {7 | 2u << 7 | 2u << 19 | 3u << 22 | 4u << 25 | 5u << 28,
                 (u32)base,
                 (u32)(base >> 32) | 3u << 21,
                 1u << 28,
                 7 | 3u << 23,
                 7,
                 0,
                 1u << 4};
    DsState ds = {0};
    ds.tgt.count = 1;
    DrawOwner owner = {0};
    DrawClear clear = {.color_mask = 15};
    for (u32 pass = 0; pass < 2; pass++) {
        for (u32 face = 0; face < 6; face++) {
            ds.tgt.color[0] = (DsSurf){.gva = base + 1024 * face, .width = 8, .height = 8, .format = 0xd5};
            float color[] = {(face + 1) / 8.f, pass ? 1 : 0, 0, 1};
            memcpy(clear.color, color, 16);
            g_renderer->clear(&ds, &clear, &owner);
        }
        MtSurface* cube = mt_texture(tic);
        CHECK(cube->layers == 6 && cube->levels == 2 && !cube->target);
        CHECK(mt_target(&ds.tgt.color[0], 0)->target);
        MtBuffer out = mt_upload(6 * 2048, 256);
        [out.buffer retain];
        mt_end();
        id<MTLBlitCommandEncoder> e = [mt_command() blitCommandEncoder];
        for (u32 face = 0; face < 6; face++)
            [e copyFromTexture:cube->texture
                             sourceSlice:face
                             sourceLevel:0
                            sourceOrigin:MTLOriginMake(0, 0, 0)
                              sourceSize:MTLSizeMake(8, 8, 1)
                                toBuffer:out.buffer
                       destinationOffset:out.offset + face * 2048
                  destinationBytesPerRow:256
                destinationBytesPerImage:2048];
        [e endEncoding];
        mt_finish();
        for (u32 face = 0; face < 6; face++)
            for (u32 y = 0; y < 8; y++)
                for (u32 x = 0; x < 8; x++) {
                    u8* pixel = out.bytes + face * 2048 + y * 256 + x * 4;
                    CHECK(abs(pixel[0] - (int)lroundf((face + 1) * 255 / 8.f)) <= 1 && pixel[1] == (pass ? 255 : 0) &&
                          pixel[2] == 0 && pixel[3] == 255);
                }
        [out.buffer release];
    }
    return 0;
}
static int check_guest_compute(void) {
    const u64 base = 0x700000000ull, cpu = HEAP_BASE + 0x1c0000;
    gmmu_map(base, cpu, 0x40000);
    u64 pointer0 = 0x4c98078000070000ull | (0xc4ull << 20), pointer1 = 0x4c98078000070001ull | (0xc5ull << 20);
    const u64 writer[] = {pointer0, pointer1, 0x0100000000071002ull | (0x5eedull << 20), 0xeedc200000070002ull,
                          0xe30000000007000full};
    const u64 reader[] = {pointer0, pointer1, 0xeed4200000070002ull, 0xeedc200000470002ull, 0xe30000000007000full};
    program(base, writer, 5, 2);
    program(base + 0x1000, reader, 5, 2);
    u64 data = base + 0x8000;
    u32 descriptor[] = {(u32)data, (u32)(data >> 32), 16};
    gmem_write(base + 0x4310, descriptor, 12);
    DispatchState dx = {.code = base, .grid = {1, 1, 1}, .block = {1, 1, 1}, .cb_on = 1};
    dx.cb_addr[0] = base + 0x4000;
    dx.cb_size[0] = 0x1000;
    u64 waits = g_mtl.waits;
    g_renderer->dispatch(&dx);
    dx.code = base + 0x1000;
    for (u32 i = 0; i < 100; i++) g_renderer->dispatch(&dx);
    CHECK(g_mtl.waits == waits); /* dependency copies stay on the GPU */
    CHECK(g_renderer->mem_pending(data, 8) && !g_renderer->mem_pending(base + 0x10000, 4));
    CHECK(gmem_r32(data) == 0x5eed && gmem_r32(data + 4) == 0x5eed);
    CHECK(!g_renderer->mem_pending(data, 8));
    /* A pending compute result follows the old mapping when the VA is remapped before a CPU read. */
    gmem_w32(data, 0);
    dx.code = base;
    g_renderer->dispatch(&dx);
    const u64 replacement = HEAP_BASE + 0x300000;
    memset(GP(replacement), 0x77, 0x10000);
    gmmu_map(base, replacement, 0x10000);
    CHECK(snx_ld_le32(GP(cpu + 0x8000)) == 0x5eed);
    CHECK(snx_ld_le32(GP(replacement + 0x8000)) == 0x77777777);
    return 0;
}
static int check_depth(void) {
    const u64 base = 0x400000000ull, cpu = HEAP_BASE + 0x100000;
    gmmu_map(base, cpu, 0x40000);
    const u32 modes[] = {0x14, 0x15, 0x16, 0x19};
    for (u32 j = 0; j < 4; j++) {
        u32 mode = modes[j], bpp = mode == 0x19 ? 8 : 4;
        DsState ds = {0};
        ds.tgt.depth = (DsSurf){.gva = base + j * 0x10000, .width = 17, .height = 9, .format = mode, .mem = 1u << 4};
        DrawClear clear = {.aspects = 3, .depth = .5, .stencil = 37};
        DrawOwner owner = {0};
        g_renderer->clear(&ds, &clear, &owner);
        g_renderer->rt_flush(ds.tgt.depth.gva);
        for (u32 y = 0; y < 9; y++)
            for (u32 x = 0; x < 17; x++) {
                u64 at = bl_offset(x * bpp, y, 0, 17 * bpp, 9, 1, 0);
                u32 value = snx_ld_le32(GP(cpu + j * 0x10000 + at));
                CHECK(value == (mode == 0x14   ? 0x80000025
                                : mode == 0x15 ? 0x800000
                                : mode == 0x16 ? 0x25800000
                                               : 0x3f000000));
                if (mode == 0x19) CHECK(snx_ld_le32(GP(cpu + j * 0x10000 + at + 4)) == 37);
            }
    }
    return 0;
}
static int check_frames(void) {
    const u32 w = 32, h = 16;
    const i32 crop[] = {4, 2, 20, 10};
    u32* pixels = (u32*)GP(HEAP_BASE);
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) pixels[y * w + x] = 0xff000000u | x | y << 8 | 0x600000;
    u8 out[16 * 8 * 4];
    for (u32 flip = 0; flip < 4; flip++) {
        g_renderer->present_buffer(HEAP_BASE, w, h, w * 4, 0, 0, 1, crop, flip, 0, 0, 0);
        CHECK(!g_renderer->thumbnail(out, 16, 8));
        for (u32 y = 0; y < 8; y++)
            for (u32 x = 0; x < 16; x++) {
                u32 sx = 4 + ((flip & 1) ? 15 - x : x), sy = 2 + ((flip & 2) ? 7 - y : y);
                CHECK(snx_ld_le32(out + (y * 16 + x) * 4) == pixels[sy * w + sx]);
            }
    }
    pixels[0] = 0x00030201;
    const i32 rgbx[] = {0, 0, 1, 1};
    g_renderer->present_buffer(HEAP_BASE, w, h, w * 4, 0, 0, 2, rgbx, 0, 0, 0, 0);
    u8 opaque[4];
    CHECK(!g_renderer->thumbnail(opaque, 1, 1));
    CHECK(snx_ld_le32(opaque) == 0xff030201);
    u64 gva = 0x100000000ull;
    gmmu_map(gva, HEAP_BASE + 0x10000, 0x10000);
    DsState ds = {0};
    ds.tgt.count = 1;
    ds.tgt.color[0] = (DsSurf){.gva = gva, .width = w, .height = h, .format = 0xd5};
    DrawClear clear = {.color_mask = 15};
    float red[] = {1, 0, 0, 1};
    memcpy(clear.color, red, 16);
    DrawOwner owner = {0};
    g_renderer->clear(&ds, &clear, &owner);
    const i32 full[] = {0, 0, 0, 0};
    g_renderer->present_buffer(HEAP_BASE + 0x10000, w, h, w * 4, 3, 0, 1, full, 0, 0, 0, 0);
    u8 thumbnail[32 * 16 * 4];
    CHECK(!g_renderer->thumbnail(thumbnail, w, h));
    for (u32 i = 0; i < w * h; i++) CHECK(snx_ld_le32(thumbnail + 4 * i) == 0xff0000ff);
    g_renderer->rt_flush(gva);
    u8* raw = GP(HEAP_BASE + 0x10000);
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) CHECK(snx_ld_le32(raw + bl_offset(x * 4, y, 0, w * 4, h, 0, 0)) == 0xff0000ff);
    /* Repeated presents with new CPU pixels must not retain one allocation per frame. */
    g_renderer->idle();
    u64 baseline = g_mtl.device.currentAllocatedSize;
    for (u32 i = 0; i < 300; i++) {
        pixels[0] = 0xff000000 | i;
        g_renderer->present_buffer(HEAP_BASE, w, h, w * 4, 0, 0, 1, full, 0, 0, 0, 0);
    }
    g_renderer->idle();
    CHECK(g_mtl.device.currentAllocatedSize < baseline + (16u << 20));
    CHECK(g_mtl.surface_bytes <= g_mtl.budget);
    CHECK(g_mtl.completed_gpu_ns > 0);
    return 0;
}
/* Remapping a GPU address must land the old target in its original backing, never the new allocation. */
static int check_surface_remap(void) {
    const u64 base = 0xc00000000ull, a = HEAP_BASE + 0x280000, b = HEAP_BASE + 0x290000;
    memset(GP(a), 0x31, 0x10000);
    memset(GP(b), 0x70, 0x10000);
    gmmu_map(base, a, 0x10000);
    DsState ds = {0};
    ds.tgt.count = 1;
    ds.tgt.color[0] = (DsSurf){.gva = base, .width = 16, .height = 8, .format = 0xd5};
    DrawClear clear = {.color_mask = 15};
    DrawOwner owner = {0};
    float red[] = {1, 0, 0, 1};
    memcpy(clear.color, red, 16);
    g_renderer->clear(&ds, &clear, &owner);
    gmmu_map(base, b, 0x10000);
    g_renderer->rt_flush(base);
    g_renderer->idle();
    CHECK(snx_ld_le32(GP(a)) == 0xff0000ff);
    CHECK(snx_ld_le32(GP(b)) == 0x70707070);
    /* CPU backing changes also invalidate GPU surfaces before those pages are released. */
    g_renderer->clear(&ds, &clear, &owner);
    CHECK(!mem_unmap(b, 0x10000));
    CHECK(!mem_map(b, 0x10000, MS_NORMAL, PERM_RW));
    memset(GP(b), 0x72, 0x10000);
    g_renderer->rt_flush(base);
    g_renderer->idle();
    CHECK(!mt_surface_find(base, 0));
    CHECK(snx_ld_le32(GP(b)) == 0x72727272);
    return 0;
}
/* Small mip/face targets must not churn the entry table before reaching the byte budget. */
static int check_surface_capacity(void) {
    mt_finish();
    mt_feedback_forget();
    mt_surface_forget();
    const u64 base = 0xb00000000ull;
    gmmu_map(base, HEAP_BASE, 0x400000);
    DsState ds = {0};
    ds.tgt.count = 1;
    ds.tgt.color[0] = (DsSurf){.gva = base, .width = 8, .height = 8, .format = 0xd5};
    DrawClear clear = {.color_mask = 15, .color = {1, 0, 0, 1}};
    DrawOwner owner = {0};
    u64 evictions = g_mtl.stat.evictions;
    for (u32 i = 0; i < 2048; i++) {
        ds.tgt.color[0].gva = base + (u64)i * 512;
        g_renderer->clear(&ds, &clear, &owner);
    }
    CHECK(g_mtl.stat.evictions == evictions);
    CHECK(mt_surface_find(base, 0));
    CHECK(mt_surface_find(base + 2047ull * 512, 0));
    CHECK(g_mtl.surface_bytes <= g_mtl.budget);
    return 0;
}
static int check_large_bands_and_cache(void) {
    const u64 base = 0x900000000ull;
    gmmu_map(base, HEAP_BASE, 0x400000);
    DsState ds = {0};
    ds.tgt.count = 1;
    ds.tgt.color[0] = (DsSurf){.gva = base, .width = 1024, .height = 128, .format = 0xc0, .mem = 5u << 4};
    DrawClear clear = {.color_mask = 15};
    DrawOwner owner = {0};
    float color[] = {.25, .5, .75, 1};
    memcpy(clear.color, color, 16);
    g_renderer->clear(&ds, &clear, &owner);
    g_renderer->rt_flush(base);
    const u32 xs[] = {0, 511, 1023}, ys[] = {0, 63, 127};
    for (u32 y = 0; y < 3; y++)
        for (u32 x = 0; x < 3; x++)
            CHECK(!memcmp(GP(HEAP_BASE) + bl_offset(xs[x] * 16, ys[y], 0, 1024 * 16, 128, 5, 0), color, 16));
    /* More than one cache budget of immutable images must evict and reuse bounded staging pages. */
    memset(GP(HEAP_BASE), 0, 0x400000);
    for (u32 i = 0; i < 80; i++) {
        @autoreleasepool {
            u64 address = 0xa00000000ull + ((u64)i << 22);
            gmmu_map(address, HEAP_BASE, 0x400000);
            g_mtl.bind_epoch++;
            u32 tic[] = {0x1c | 2u << 7 | 2u << 19 | 3u << 22 | 4u << 25 | 5u << 28,
                         (u32)address,
                         (u32)(address >> 32) | 3u << 21,
                         0,
                         1023 | 1u << 23,
                         1023,
                         0,
                         0};
            CHECK(mt_texture(tic));
            CHECK(g_mtl.surface_bytes <= g_mtl.budget);
        }
    }
    mt_finish();
    CHECK(g_mtl.device.currentAllocatedSize < g_mtl.budget + (64u << 20));
    return 0;
}
int main(void) {
    @autoreleasepool {
        MtCompletions completions = {0};
        CHECK(mt_complete(&completions, 2) == 0);
        CHECK(mt_complete(&completions, 1) == 2);
        CHECK(mt_complete(&completions, 4) == 2);
        CHECK(mt_complete(&completions, 3) == 4);
        CHECK(mt_complete(&completions, 2) == 4);
        g_settings.renderer = 1;
        g_settings.precise_float = 2;
        g_settings.metal_cache_budget = 64;
        g_opt_headless = 1;
        renderer_select();
        CHECK(g_renderer == &metal_renderer);
        CHECK(!ini_deprecated("renderer") && ini_find(g_graphics_ini, "renderer"));
        if (!g_renderer->start()) {
            fprintf(stderr, "Metal unavailable: %s\n", g_renderer->start_failure());
            return 77;
        }
        CHECK(!g_shader_no_contraction);
        mem_init();
        CHECK(!mem_map(HEAP_BASE, 0x400000, MS_NORMAL, PERM_RW));
        nv_init();
        CHECK(!check_compute());
        CHECK(!check_upload_lifetime());
        CHECK(!check_indices());
        CHECK(!check_layout());
        CHECK(!check_frames());
        CHECK(!check_draw());
        CHECK(!check_dma());
        CHECK(!check_depth());
        CHECK(!check_texture_views());
        CHECK(!check_color_depth_compare());
        CHECK(!check_cubemap_alias());
        CHECK(!check_guest_compute());
        CHECK(!check_surface_remap());
        CHECK(!check_large_bands_and_cache());
        CHECK(!check_surface_capacity());
        for (u32 i = 0; i < _dyld_image_count(); i++) CHECK(!strstr(_dyld_get_image_name(i), "MoltenVK"));
        g_renderer->reset();
        puts(
            "Native Metal: SPIR-V/MSL compute, 3D layout conversion, crop/flip, clears/readback and 300-frame memory checks, Maxwell draws, cubemap aliases, GPU index conversion, storage chaining, DMA, packed depth/stencil and cache pressure passed");
        return 0;
    }
}
