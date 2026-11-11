/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/inkypaint_graphics.h"
#include <string.h>
#include <stdlib.h>
#include <xxhash.h>

MtContext g_mtl;
/* Sum completed GPU execution per presented frame. CPU compilation, queue starvation and pacing are excluded.
   Retirement runs on the GPU thread; the asynchronous completion callbacks never mutate the quality policy. */
#define MT_TIMING_FRAMES (MTL_FLIGHTS + 2)
static struct {
    u64 tag, ns;
    u32 pending;
    int closed;
} frame_time[MT_TIMING_FRAMES];
static u64 timing_frame, flight_frame[MTL_FLIGHTS];
static void timing_ready(void) {
    for (;;) {
        u32 i = timing_frame % MT_TIMING_FRAMES;
        if (frame_time[i].tag != timing_frame + 1 || !frame_time[i].closed || frame_time[i].pending) return;
        g_mtl.completed_gpu_ns = frame_time[i].ns;
        inkypaint_graphics_gpu_time(g_mtl.completed_gpu_ns);
        memset(&frame_time[i], 0, sizeof frame_time[i]);
        timing_frame++;
    }
}
static u32 timing_slot(void) {
    u32 i = g_mtl.frames % MT_TIMING_FRAMES;
    if (!frame_time[i].tag) frame_time[i].tag = g_mtl.frames + 1;
    if (frame_time[i].tag != g_mtl.frames + 1) fatal("Metal GPU timing exceeded its bounded frame queue");
    return i;
}
void mt_frame_end(void) {
    frame_time[timing_slot()].closed = 1;
    timing_ready();
}
void mt_lock(void) { pthread_mutex_lock(&g_mtl.lock); }
void mt_unlock(void) { pthread_mutex_unlock(&g_mtl.lock); }
void mt_end(void) {
    if (g_mtl.render) {
        MtSurface *color[8], *depth = g_mtl.pass_depth;
        memcpy(color, g_mtl.pass_color, sizeof color);
        u32 draws = g_mtl.pass_draws;
        g_mtl.pass_draws = 0;
        [g_mtl.render endEncoding];
        [g_mtl.render release];
        g_mtl.render = nil;
        memset(g_mtl.pass_color, 0, sizeof g_mtl.pass_color);
        if (g_mtl.dump) {
            g_mtl.pass_depth = NULL;
            g_mtl.pass_visibility = g_mtl.pass_counting = 0;
            mt_dump_pass(color, depth, draws);
        }
        g_mtl.pass_depth = NULL;
        g_mtl.pass_visibility = g_mtl.pass_counting = 0;
    }
}
int mt_in_pass(const MtSurface* s) {
    if (!g_mtl.render) return 0;
    if (g_mtl.pass_depth == s) return 1;
    for (u32 i = 0; i < 8; i++)
        if (g_mtl.pass_color[i] == s) return 1;
    return 0;
}
void mt_check(void) {
    if (g_mtl.device.currentAllocatedSize > g_mtl.peak_allocation)
        g_mtl.peak_allocation = g_mtl.device.currentAllocatedSize;
}
static void retire(u32 slot, u32 why) {
    id<MTLCommandBuffer> c = g_mtl.flight[slot];
    if (!c) return;
    if (c.status < MTLCommandBufferStatusCompleted) {
        u64 t = plat_ns();
        g_mtl.waits++;
        [c waitUntilCompleted];
        g_mtl.stat.waits[why]++;
        g_mtl.stat.wait_ns[why] += plat_ns() - t;
    }
    if (c.status == MTLCommandBufferStatusError) {
        for (id<MTLCommandBufferEncoderInfo> info in c.error.userInfo[MTLCommandBufferEncoderInfoErrorKey])
            WARN("metal: encoder %s, error state %lu, signposts %s\n", info.label.UTF8String,
                 (unsigned long)info.errorState, info.debugSignposts.description.UTF8String);
        fatal("Metal command buffer failed: %s", c.error.localizedDescription.UTF8String);
    }
    mt_submission_done(g_mtl.flight_serial[slot]);
    u64 ns = c.GPUEndTime > c.GPUStartTime ? (u64)((c.GPUEndTime - c.GPUStartTime) * 1e9) : 0;
    g_mtl.stat.gpu_ns += ns;
    u32 frame = flight_frame[slot] % MT_TIMING_FRAMES;
    frame_time[frame].ns += ns;
    frame_time[frame].pending--;
    timing_ready();
    [c release];
    g_mtl.flight[slot] = nil;
    [g_mtl.flight_held[slot] release];
    g_mtl.flight_held[slot] = nil;
}
id<MTLCommandBuffer> mt_command(void) {
    if (!g_mtl.command) {
        /* The submissions the GPU has finished cost no wait. The slot this one takes must be free. */
        for (u32 i = 0; i < MTL_FLIGHTS; i++)
            if (g_mtl.flight[i] && g_mtl.flight[i].status >= MTLCommandBufferStatusCompleted) retire(i, MT_WHY_FLIGHT);
        retire(g_mtl.slot, MT_WHY_FLIGHT);
        if (getenv("MTL_DEBUG_LAYER")) {
            MTLCommandBufferDescriptor* descriptor = [[MTLCommandBufferDescriptor alloc] init];
            descriptor.errorOptions = MTLCommandBufferErrorOptionEncoderExecutionStatus;
            descriptor.retainedReferences = YES;
            g_mtl.command = [[g_mtl.queue commandBufferWithDescriptor:descriptor] retain];
            [descriptor release];
        } else
            g_mtl.command = [[g_mtl.queue commandBuffer] retain];
        if (!g_mtl.command) fatal("Metal could not allocate a command buffer");
        g_mtl.command.label = @"Inkypaint native Metal";
        g_mtl.held = [[NSMutableArray alloc] init];
    }
    return g_mtl.command;
}
void mt_hold(id object) {
    if (object) {
        mt_command();
        [g_mtl.held addObject:object];
    }
}
/* Read-only guest snapshots of the open batch (mt_guest_shared). Their pages live until the batch is submitted. */
static struct {
    u64 address, size, epoch, generation;
    MtBuffer data;
} shared[256];
static u32 nshared;
void mt_why(u32 why) { g_mtl.why = why; }
void mt_stat_report(void) {
    static const char* const names[MT_WHYS] = {"other", "flight", "batch",  "pages",   "upload", "flush", "land",
                                               "idle",  "barrier", "dma",   "stream",  "present", "read"};
    char line[1024];
    int at = 0;
    for (u32 i = 0; i < MT_WHYS; i++)
        if (g_mtl.stat.submits[i] || g_mtl.stat.waits[i])
            at += snprintf(line + at, sizeof line - (size_t)at, " %s %llu/%llu/%llums", names[i],
                           (unsigned long long)g_mtl.stat.submits[i], (unsigned long long)g_mtl.stat.waits[i],
                           (unsigned long long)(g_mtl.stat.wait_ns[i] / 1000000));
    static u64 last;
    u64 now = plat_ns();
    LOG("metal: 120 frames in %llu ms; by reason (submits/waits/blocked):%s; GPU busy %llu ms\n",
        (unsigned long long)((now - last) / 1000000), line, (unsigned long long)(g_mtl.stat.gpu_ns / 1000000));
    last = now;
    LOG("metal: guest bytes: vertex %llu KiB, index %llu KiB, constant %llu KiB, storage %llu KiB; shared %llu hits "
        "(%llu KiB saved); kept %llu hits, %llu checks (%llu KiB), %llu loads (%llu KiB)\n",
        (unsigned long long)(g_mtl.stat.vertex_bytes >> 10), (unsigned long long)(g_mtl.stat.index_bytes >> 10),
        (unsigned long long)(g_mtl.stat.constant_bytes >> 10), (unsigned long long)(g_mtl.stat.storage_bytes >> 10),
        (unsigned long long)g_mtl.stat.shared_hits, (unsigned long long)(g_mtl.stat.shared_bytes >> 10),
        (unsigned long long)g_mtl.stat.kept_hits, (unsigned long long)g_mtl.stat.kept_checks,
        (unsigned long long)(g_mtl.stat.kept_check_bytes >> 10), (unsigned long long)g_mtl.stat.kept_loads,
        (unsigned long long)(g_mtl.stat.kept_load_bytes >> 10));
    LOG("metal: passes %llu, draws %llu, clears %llu, computes %llu; uploads %llu (%llu KiB), flushes %llu (%llu KiB), "
        "hashes %llu (%llu KiB, %llu ms), guest copies %llu (%llu KiB, %llu ms), overlays %llu, landings %llu, "
        "evictions %llu, allocations %llu, settles %llu; releases %llu (%llu drains); shaders %llu fast, %llu slow "
        "(%llu ms)\n",
        (unsigned long long)g_mtl.stat.passes, (unsigned long long)g_mtl.stat.draws,
        (unsigned long long)g_mtl.stat.clears, (unsigned long long)g_mtl.stat.computes,
        (unsigned long long)g_mtl.stat.uploads, (unsigned long long)(g_mtl.stat.upload_bytes >> 10),
        (unsigned long long)g_mtl.stat.flushes, (unsigned long long)(g_mtl.stat.flush_bytes >> 10),
        (unsigned long long)g_mtl.stat.hashes, (unsigned long long)(g_mtl.stat.hash_bytes >> 10),
        (unsigned long long)(g_mtl.stat.hash_ns / 1000000), (unsigned long long)g_mtl.stat.guest_copies,
        (unsigned long long)(g_mtl.stat.guest_bytes >> 10), (unsigned long long)(g_mtl.stat.copy_ns / 1000000),
        (unsigned long long)g_mtl.stat.pending_overlays, (unsigned long long)g_mtl.stat.landings,
        (unsigned long long)g_mtl.stat.evictions, (unsigned long long)g_mtl.stat.allocations,
        (unsigned long long)g_mtl.stat.settles, (unsigned long long)g_mtl.stat.releases,
        (unsigned long long)g_mtl.stat.release_drains, (unsigned long long)g_mtl.stat.shader_fast,
        (unsigned long long)g_mtl.stat.shader_slow, (unsigned long long)(g_mtl.stat.shader_ns / 1000000));
    memset(&g_mtl.stat, 0, sizeof g_mtl.stat);
}
void mt_submit(int wait) {
    u32 why = g_mtl.why;
    g_mtl.why = MT_WHY_OTHER;
    mt_end();
    if (g_mtl.command) {
        g_mtl.stat.submits[why]++;
        id<MTLCommandBuffer> c = g_mtl.command;
        u64 serial = g_mtl.submits + 1;
        [c addCompletedHandler:^(id<MTLCommandBuffer> buffer) {
          if (buffer.status == MTLCommandBufferStatusCompleted) mt_submission_done(serial);
        }];
        g_mtl.flight_serial[g_mtl.slot] = serial;
        flight_frame[g_mtl.slot] = g_mtl.frames;
        frame_time[timing_slot()].pending++;
        [c commit];
        g_mtl.flight[g_mtl.slot] = c;
        g_mtl.flight_held[g_mtl.slot] = g_mtl.held;
        g_mtl.held = nil;
        g_mtl.slot = (g_mtl.slot + 1) % MTL_FLIGHTS;
        nshared = 0;
        g_mtl.snapshot_batch_bytes = 0;
        g_mtl.command = nil;
        g_mtl.submits++;
        /* Command buffers retain their resources until completion. Releasing our upload pages cannot free them early. */
        for (u32 i = 0; i < g_mtl.npages; i++) [g_mtl.pages[i].buffer release];
        memset(g_mtl.pages, 0, sizeof g_mtl.pages);
        g_mtl.page = g_mtl.npages = 0;
    }
    if (wait)
        for (u32 i = 0; i < MTL_FLIGHTS; i++) retire((g_mtl.slot + i) % MTL_FLIGHTS, why);
    mt_check();
}
void mt_finish(void) { mt_submit(1); }
MtBuffer mt_upload(u64 size, u32 alignment) {
    MtBuffer out = {0};
    if (!size || size > MTL_BATCH_BYTES || !alignment || (alignment & (alignment - 1)))
        fatal("Metal upload of %llu bytes exceeds the bounded batch (%u MiB)", (unsigned long long)size,
              MTL_BATCH_BYTES >> 20);
    mt_command();
    if (g_mtl.npages) {
        MtBuffer* p = &g_mtl.pages[g_mtl.npages - 1];
        u64 at = (p->offset + alignment - 1) & ~(u64)(alignment - 1);
        if (at + size <= p->buffer.length) {
            /* A later allocation during this API call can submit and release this page before
               the caller has encoded this slice. Reused pages need the same scope hold as new ones. */
            [[p->buffer retain] autorelease];
            out = (MtBuffer){p->buffer, at, (u8*)p->buffer.contents + at};
            p->offset = at + size;
            return out;
        }
    }
    u64 total = 0;
    for (u32 i = 0; i < g_mtl.npages; i++) total += g_mtl.pages[i].buffer.length;
    u64 cap = size > MTL_UPLOAD_PAGE ? (size + 255) & ~255ull : MTL_UPLOAD_PAGE;
    /* Never submit an encoder while it is open. Resource setup can split a batch between encoders. */
    if (total + cap > MTL_BATCH_BYTES || g_mtl.npages == 16) {
        mt_why(MT_WHY_PAGES);
        mt_submit(0);
        mt_command();
    }
    id<MTLBuffer> b = [g_mtl.device newBufferWithLength:cap options:MTLResourceStorageModeShared];
    if (!b) fatal("Metal could not allocate %llu upload bytes", (unsigned long long)cap);
    b.label = @"Inkypaint bounded upload page";
    /* A resource binding being assembled may outlive a mid-setup submit. Its API-call pool keeps the page until
       encoders have retained it. Large texture bands have shorter pools after their commands are submitted. */
    [[b retain] autorelease];
    g_mtl.pages[g_mtl.npages++] = (MtBuffer){b, size, b.contents};
    g_mtl.uploads += cap;
    return (MtBuffer){b, 0, b.contents};
}
MtBuffer mt_guest(u64 address, u64 size) {
    MtBuffer b = mt_upload(size, 256);
    g_mtl.stat.guest_copies++;
    g_mtl.stat.guest_bytes += size;
    if (address)
        mt_guest_copy(address, b, size);
    else
        memset(b.bytes, 0, size);
    return b;
}
MtBuffer mt_guest_shared(u64 address, u64 size) {
    u64 epoch = __atomic_load_n(&g_mtl.memory_epoch, __ATOMIC_ACQUIRE);
    if (!address || mt_mem_pending(address, size)) return mt_guest(address, size);
    for (u32 i = 0; i < nshared; i++)
        if (shared[i].address == address && shared[i].size == size && shared[i].epoch == epoch &&
            !gpu_mem_dirty_since(shared[i].generation, address, size)) {
            g_mtl.stat.shared_hits++;
            g_mtl.stat.shared_bytes += size;
            [[shared[i].data.buffer retain] autorelease];
            return shared[i].data;
        }
    u64 generation = gpu_mem_generation();
    MtBuffer b = mt_guest(address, size);
    /* mt_guest can submit the batch: the copy then belongs to the next one, as this draw does. */
    if (nshared < 256) {
        shared[nshared].address = address;
        shared[nshared].size = size;
        shared[nshared].epoch = epoch;
        shared[nshared].generation = generation;
        shared[nshared++].data = b;
    }
    return b;
}

#define MT_KEPT        2048
#define MT_KEPT_PROBES 8
#define MT_KEPT_BYTES  (96u << 20)
#define MT_KEPT_MIN    1024
static struct {
    u64 address, size, hash, epoch, generation, used;
    id<MTLBuffer> buffer;
    u32 changes; /* the bytes differed this many checks in a row: from 3, the range is copied for each batch */
} kept[MT_KEPT];
static u64 kept_bytes;
static void kept_drop(u32 i) {
    if (kept[i].buffer) kept_bytes -= kept[i].size;
    [kept[i].buffer release];
    memset(&kept[i], 0, sizeof kept[i]);
}
void mt_kept_forget(void) {
    for (u32 i = 0; i < MT_KEPT; i++) kept_drop(i);
}
MtBuffer mt_guest_kept(u64 address, u64 size) {
    const u8* host = address && size >= MT_KEPT_MIN && !mt_mem_pending(address, size) ? gmem_host(address, size) : NULL;
    if (g_mtl.old & 8) return mt_guest(address, size);
    if (!host) return mt_guest_shared(address, size);
    u64 epoch = __atomic_load_n(&g_mtl.memory_epoch, __ATOMIC_ACQUIRE), generation = gpu_mem_generation();
    u32 first = (u32)(((address >> 4) * 0x9E3779B97F4A7C15ull ^ size * 0xC2B2AE3D27D4EB4Full) >> 40) % MT_KEPT;
    u32 slot = first;
    for (u32 p = 0; p < MT_KEPT_PROBES; p++) {
        u32 i = (first + p) % MT_KEPT;
        if (kept[i].used < kept[slot].used) slot = i;
        if (kept[i].address != address || kept[i].size != size) continue;
        slot = i;
        kept[i].used = ++g_mtl.serial;
        if (kept[i].changes >= 3) return mt_guest_shared(address, size);
        if (kept[i].epoch != epoch || gpu_mem_dirty_since(kept[i].generation, address, size)) {
            g_mtl.stat.kept_checks++;
            g_mtl.stat.kept_check_bytes += size;
            if (XXH3_64bits(host, size) != kept[i].hash) {
                kept[i].changes++;
                break;
            }
            kept[i].changes = 0;
            kept[i].epoch = epoch;
            kept[i].generation = generation;
        }
        g_mtl.stat.kept_hits++;
        [[kept[i].buffer retain] autorelease];
        return (MtBuffer){kept[i].buffer, 0, kept[i].buffer.contents};
    }
    if (kept[slot].address == address && kept[slot].size == size && kept[slot].changes >= 3)
        return mt_guest_shared(address, size);
    u32 changes = kept[slot].address == address && kept[slot].size == size ? kept[slot].changes : 0;
    kept_drop(slot);
    /* Command buffers that still read the old buffer hold it. The new bytes get a buffer of their own. */
    id<MTLBuffer> buffer = [g_mtl.device newBufferWithBytes:host length:size options:MTLResourceStorageModeShared];
    if (!buffer) return mt_guest_shared(address, size);
    buffer.label = @"Inkypaint kept guest data";
    kept[slot].address = address;
    kept[slot].size = size;
    kept[slot].hash = XXH3_64bits(buffer.contents, size);
    kept[slot].epoch = epoch;
    kept[slot].generation = generation;
    kept[slot].used = ++g_mtl.serial;
    kept[slot].buffer = buffer;
    kept[slot].changes = changes;
    kept_bytes += size;
    g_mtl.stat.kept_loads++;
    g_mtl.stat.kept_load_bytes += size;
    while (kept_bytes > MT_KEPT_BYTES) {
        u32 oldest = MT_KEPT;
        for (u32 i = 0; i < MT_KEPT; i++)
            if (kept[i].buffer && i != slot && (oldest == MT_KEPT || kept[i].used < kept[oldest].used)) oldest = i;
        if (oldest == MT_KEPT) break;
        kept_drop(oldest);
    }
    [[buffer retain] autorelease];
    return (MtBuffer){buffer, 0, buffer.contents};
}
