/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_METAL_H
#define SNX_METAL_H
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include "nx/gpu/renderer.h"
#include "nx/gpu/texture/descriptor.h"
#include "nx/gpu/texture/blocklinear.h"
#include "nx/runtime/platform/plat.h"
#include <pthread.h>

/* All Metal calls and guest readbacks are serialized. Guest memory hooks may reenter on the same thread. */
#define MTL_SCOPE          @autoreleasepool
#define MTL_BATCH_BYTES    (32u << 20)
#define MTL_UPLOAD_PAGE    (4u << 20)
#define MTL_SURFACES       4096
#define MTL_FLIGHTS        6 /* command buffers the GPU thread can be ahead of the GPU */
#define MTL_SHADERS        512
#define MTL_PIPES          512
#define MTL_PUSH_INDEX     30
#define MTL_ARGUMENT_INDEX 0

typedef struct {
    id<MTLBuffer> buffer;
    u64 offset;
    u8* bytes;
} MtBuffer;
/* Why a command buffer was submitted or waited for. mt_why names the next mt_submit's reason. */
enum {
    MT_WHY_OTHER,
    MT_WHY_FLIGHT,
    MT_WHY_BATCH,
    MT_WHY_PAGES,
    MT_WHY_UPLOAD,
    MT_WHY_FLUSH,
    MT_WHY_LAND,
    MT_WHY_IDLE,
    MT_WHY_BARRIER,
    MT_WHY_DMA,
    MT_WHY_STREAM,
    MT_WHY_PRESENT,
    MT_WHY_READ,
    MT_WHYS
};
typedef struct {
    MTLPixelFormat pixel;
    u8 bpp, bw, bh, integer, sint, depth, stencil;
} MtFormat;
typedef struct {
    u64 address, size, used, checked, memory_hash, generation, pin, revision, alias_hash;
    u32 width, height, depth, layers, levels, pitch, bh, bd, layout, key, zeta;
    MtFormat format;
    id<MTLTexture> texture;
    struct {
        u32 swizzle, levels;
        MTLPixelFormat pixel;
        id<MTLTexture> texture;
    } views[8];
    u32 next_view;
    int target, dirty, cpu;
    /* A whole-surface clear waits for the pass that next loads the surface: bit 0 color, 1 depth, 2 stencil. */
    u32 clear, clear_stencil;
    double clear_color[4], clear_depth;
    /* memory_hash covers samples of the memory when sampled is set, and full_hash all of it as of frame full_frame.
       stable counts the checks that found the memory unchanged. */
    int sampled;
    u32 stable;
    u64 full_hash, full_frame;
    u64 seen;             /* the GPU write generation at the last check that found no write */
    u64 alias_epoch;      /* the target set (target_epoch) that aliased was found for */
    int aliased;          /* a target lies in this texture's memory */
    u32 type;             /* MTLTextureType */
    u16 chain;            /* the next surface of the same address bucket, as index + 1 */
} MtSurface;
typedef struct {
    u64 hash, used, identity;
    int stage, failed;
    ShaderInfo info;
    id<MTLFunction> function;
    id<MTLArgumentEncoder> arguments;
    id<MTLComputePipelineState> compute;
    /* IDs match SPIRV-Cross's explicit mapping: two IDs per descriptor, texture then sampler. */
    u32 push_index;
    u8 active[SNX_VKB_END];
    u32 nreads;
    struct {
        u32 bank, offset, value;
    } reads[128];
} MtShader;

typedef struct {
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLCommandBuffer> command, flight[MTL_FLIGHTS];
    u64 flight_serial[MTL_FLIGHTS];
    NSMutableArray* held;
    NSMutableArray* flight_held[MTL_FLIGHTS];
    id<MTLRenderCommandEncoder> render;
    /* The attachments of the open render pass (render), and whether it has the visibility buffer and counts. */
    void* pass_color[8];
    void* pass_depth;
    int pass_visibility, pass_counting;
    id<MTLComputePipelineState> layout;
    id<MTLLibrary> utility;
    CAMetalLayer* layer;
    pthread_mutex_t lock;
    MtBuffer pages[16];
    u32 page, npages, slot;
    u64 serial, uploads, submits, waits, frames, surface_bytes, budget, memory_epoch, bind_epoch;
    u64 completed_gpu_ns;
    u64 peak_allocation, snapshot_batch_bytes;
    MtSurface surfaces[MTL_SURFACES];
    u16 chains[MTL_SURFACES]; /* surfaces by address bucket: the first one, as index + 1 */
    u64 target_epoch;         /* changes when a target comes or goes */
    MtShader shaders[MTL_SHADERS];
    MtSurface* last;
    u32 last_crop[4], last_transform;
    char failure[256];
    /* Per-interval counters for the frame report (mt_stat_report). */
    u32 why;
    int dump;       /* this frame's passes are written as pictures (SNX_MTL_RT_DUMP) */
    u32 pass_draws; /* draws in the open pass */
    u32 old; /* SNX_MTL_OLD: bits that bring back the earlier, slower paths, to compare pictures */
    int trace;
    u64 trace_first, trace_count;
    const char* note;
    struct {
        u64 submits[MT_WHYS], waits[MT_WHYS], wait_ns[MT_WHYS];
        u64 passes, draws, clears, computes, uploads, upload_bytes, flushes, flush_bytes, hashes, hash_bytes;
        u64 guest_copies, guest_bytes, evictions, allocations, landings, pending_overlays, hash_ns, copy_ns;
        u64 releases, release_drains, shader_fast, shader_slow, shader_ns, settles;
        u64 gpu_ns, shared_hits, shared_bytes, vertex_bytes, index_bytes, constant_bytes, storage_bytes;
        u64 kept_hits, kept_checks, kept_check_bytes, kept_loads, kept_load_bytes;
    } stat;
} MtContext;
extern MtContext g_mtl;
void mt_lock(void);
void mt_unlock(void);
void mt_end(void);
id<MTLCommandBuffer> mt_command(void);
void mt_hold(id object);
void mt_submit(int wait);
void mt_finish(void);
void mt_frame_end(void);
void mt_why(u32 why);
/* SNX_MTL_TRACE=first:count logs each resource event of those frames. */
#define MT_TRACE(...)                        \
    do {                                     \
        if (g_mtl.trace) LOG("mt: " __VA_ARGS__); \
    } while (0)
#define MT_NOTE(text) (g_mtl.note = (text))
void mt_stat_report(void);
MtBuffer mt_upload(u64 size, u32 alignment);
MtBuffer mt_guest(u64 address, u64 size);
/* Guest bytes that the GPU only reads. Draws of one batch that name the same bytes share one copy. */
MtBuffer mt_guest_shared(u64 address, u64 size);
/* The same, kept across batches and frames in a buffer of its own while the bytes stay the same. For vertex and
   index data: most of it never changes, and copying it for every batch was a fifth of the GPU thread. */
MtBuffer mt_guest_kept(u64 address, u64 size);
void mt_kept_forget(void);
void mt_check(void);
id<MTLFunction> mt_function(const u32* words, size_t count, int stage, int argument_buffer);
MtShader* mt_shader(const DsState* ds, const DispatchState* dx, int stage, u32 unfed, int points);
void mt_shader_forget(void);
MtFormat mt_color_format(u32 key);
MtFormat mt_depth_format(u32 key);
MtFormat mt_texture_format(u32 word, int srgb);
MTLVertexFormat mt_vertex_format(u32 size, u32 type, int bgra);
MtSurface* mt_target(const DsSurf* ds, int depth);
MtSurface* mt_clear_target(const DsSurf* ds, int depth, int preserve);
MtSurface* mt_texture(const u32 tic[8]);
id<MTLTexture> mt_texture_view(MtSurface* surface, const u32 tic[8], const u32 tsc[8]);
MtSurface* mt_frame(u64 cpu, u32 w, u32 h, u32 pitch, u32 layout, u32 bh, u32 fmt);
void mt_surface_forget(void);
id<MTLTexture> mt_sample_view(const DsState* ds, MtSurface* image, const u32 tic[8], const u32 tsc[8]);
void mt_feedback_forget(void);
/* Mapping changes run under the Metal lock, before the old guest/GPU backing disappears. */
int mt_mapping_overlap(u64 gva, u64 length, u64 address, u64 size, int full);
int mt_mapping_results(u64 address, u64 size, int full);
void mt_surface_mapping(u64 address, u64 size, int full);
void mt_surface_flush(MtSurface* s);
int mt_in_pass(const MtSurface* s);
/* Attaches s to a pass as color attachment index, or as its depth (and stencil) target, with its pending clears. */
void mt_surface_attach(MTLRenderPassDescriptor* d, MtSurface* s, u32 index, int depth);
/* Makes a pending clear happen now: before the surface is sampled, copied from or read back. */
void mt_surface_settle(MtSurface* s);
void mt_dump_pass(MtSurface* color[8], MtSurface* depth, u32 draws); /* SNX_MTL_RT_DUMP=dir, SNX_MTL_RT_DUMP_AT=frame */
void mt_dump_frame(void);
void mt_surface_census(u64 since); /* logs what the cache holds, and what was used since serial since */
void mt_surface_upload(MtSurface* s, const void* cpu);
MtSurface* mt_surface_find(u64 address, int cpu);
void mt_layout_region(MtBuffer src, MtBuffer dst, u32 wb, u32 height, u32 depth, u32 pitch, u32 bh, u32 bd, int linear,
                      int to_block, u32 y0, u32 rows, u32 z0, u32 bias);
void mt_layout(MtBuffer src, MtBuffer dst, u32 width_bytes, u32 height, u32 depth, u32 pitch, u32 bh, u32 bd,
               int linear, int to_block);
typedef struct {
    MtBuffer arguments;
    id<MTLResource> resources[160];
    MTLResourceUsage usage[160];
    u32 count;
    id<MTLSamplerState> samplers[SH_MAXTEX];
    u32 nsamplers;
    struct {
        MtBuffer data;
        u64 address, size;
    } writes[16];
    u32 nwrites;
} MtBindings;
int mt_texture_descriptor(const DsState* ds, const DispatchState* dx, int stage, const ShTex* tex, u32 tic[8],
                          u32 tsc[8]);
MtBindings mt_bind(MtShader* shader, const DsState* ds, const DispatchState* dx);
void mt_bind_use(MtBindings* bindings, id encoder, int stage);
void mt_bind_written(MtBindings* bindings, int compute);
void mt_land(void);
/* Releases: a guest-visible write (length bytes of data at address) or, with length 0, an increment of syncpoint id.
   A release happens once the commands recorded before it are done on the GPU. The stream holds its releases until
   mt_release_gate (its end or a wait), which ties them to the command buffer it submits. That buffer's completion
   handler performs them in order, after it lands the storage results of the same commands. */
void mt_release(u64 address, const void* data, u32 length, u32 id);
void mt_release_gate(void);
void mt_release_drain(void);
void mt_release_need(u64 address, u64 size);
void mt_results_done(u64 gate);
typedef struct {
    u64 prefix, mask;
} MtCompletions;
u64 mt_complete(MtCompletions* completed, u64 serial);
void mt_submission_done(u64 serial);
/* A report of the samples a counter passed, in slots below end of its generation, over base: counted when the
   release happens. */
void mt_release_samples(u64 address, u32 length, u64 ticks, u32 counter, u32 generation, u32 end, u64 base);
int mt_release_read(u64 address, void* destination, u64 size); /* renderer.h release_read */
void mt_land_over(u64 address, u64 size);                      /* lands storage results when one covers the range */
u64 mt_query_count(u32 counter, u32 generation, u32 end, u64 base);
void mt_guest_copy(u64 address, MtBuffer destination, u64 size);
int mt_mem_pending(u64 address, u64 size);
MtBuffer mt_indices(MtBuffer source, u32 count, u32 bytes, int restart, u32 restart_index);
int mt_dma(const GpuDmaOp* op);
id<MTLBuffer> mt_query_buffer(void);
#define MT_NO_OWNER 0xffffffffu /* a draw that no counter counts */
void mt_query_draw(u32 owner, id<MTLRenderCommandEncoder> encoder);
void mt_query_reset(u32 owner);
void mt_query_enable(u32 owner, int on);
int mt_query_report(u32 owner, u64 address, u32 length, u64 ticks);
void mt_query_forget(void);
void mt_render_forget(void);
void mt_render_draw(const DsState* ds, const DrawCall* dc, DrawOwner* owner);
void mt_render_clear(const DsState* ds, const DrawClear* c, const DrawOwner* owner);
void mt_render_compute(const DispatchState* dx);
void mt_ui(id<MTLRenderCommandEncoder> encoder, u32 w, u32 h);
#endif
