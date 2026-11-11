/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/options.h"
#include "nx/hle/services/nvdrv.h"
#include <string.h>
#include <math.h>

/* Storage results the GPU has still to produce, and the releases that wait for it. The GPU thread and the command
   buffers' completion handlers both use them, under results_lock. The GPU thread never waits for a command buffer
   with the lock held: a handler may need it before the wait ends. */
static pthread_mutex_t results_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    MtBuffer data;
    u64 address, size, serial; /* serial: the submission that writes data */
} pending[128];
static u32 npending;
typedef struct {
    u64 gate, address; /* gate: the submission it waits for, 0 while the stream holds it */
    u32 id, length;
    u8 data[16];
    /* samples: data's first bytes are a count of samples that passed, known when the gate is done (query.m) */
    int samples;
    u32 counter, generation, end;
    u64 base;
} MtRelease;
#define MT_RELEASES 1024
static MtRelease releases[MT_RELEASES];
static u32 nreleases;
static int landing;
static u32 results_any; /* npending + nreleases, for readers without the lock */
static void results_count(void) { __atomic_store_n(&results_any, npending + nreleases, __ATOMIC_RELEASE); }
static void perform(const MtRelease* r) {
    u8 data[16];
    memcpy(data, r->data, sizeof data);
    if (r->samples) {
        u64 count = mt_query_count(r->counter, r->generation, r->end, r->base);
        if (r->length == 4)
            snx_st_le32(data, (u32)count);
        else
            snx_st_le64(data, count);
    }
    if (r->length)
        gmem_write(r->address, data, r->length);
    else
        syncpt_incr(r->id);
}
/* A completed later submission must not publish results/releases belonging to earlier unfinished work. */
u64 mt_complete(MtCompletions* completed, u64 serial) {
    if (serial <= completed->prefix) return completed->prefix;
    u64 distance = serial - completed->prefix - 1;
    if (distance >= 64) fatal("Metal completion window exceeded the bounded flight queue");
    completed->mask |= 1ull << distance;
    while (completed->mask & 1) {
        completed->prefix++;
        completed->mask >>= 1;
    }
    return completed->prefix;
}
static MtCompletions completed_submissions;
void mt_submission_done(u64 serial) {
    pthread_mutex_lock(&results_lock);
    u64 prefix = mt_complete(&completed_submissions, serial);
    pthread_mutex_unlock(&results_lock);
    mt_results_done(prefix);
}
void mt_results_done(u64 gate) {
    pthread_mutex_lock(&results_lock);
    u32 kept = 0, done = 0;
    for (u32 i = 0; i < npending; i++) {
        if (pending[i].serial <= gate) {
            gmem_write(pending[i].address, pending[i].data.bytes, pending[i].size);
            [pending[i].data.buffer release];
        } else
            pending[kept++] = pending[i];
    }
    npending = kept;
    if (!npending) g_cs_any = g_gfx_any = 0;
    while (done < nreleases && releases[done].gate && releases[done].gate <= gate) perform(&releases[done++]);
    if (done) {
        memmove(releases, releases + done, (nreleases - done) * sizeof *releases);
        nreleases -= done;
        __atomic_store_n(&g_gpu_releases, (int)nreleases, __ATOMIC_RELEASE);
    }
    results_count();
    pthread_mutex_unlock(&results_lock);
}
void mt_land(void) {
    if (landing) return;
    pthread_mutex_lock(&results_lock);
    u32 n = npending;
    pthread_mutex_unlock(&results_lock);
    if (!n) return;
    landing = 1;
    g_mtl.stat.landings++;
    if (g_mtl.why == MT_WHY_OTHER) mt_why(MT_WHY_LAND);
    mt_finish();
    mt_results_done(g_mtl.submits);
    landing = 0;
}
void mt_release_gate(void) {
    int held = 0;
    pthread_mutex_lock(&results_lock);
    for (u32 i = nreleases; i-- && !releases[i].gate;) held = 1;
    pthread_mutex_unlock(&results_lock);
    if (!held) return;
    /* The open command buffer, or an empty one behind those in flight, carries the gate. */
    mt_command();
    u64 gate = g_mtl.submits + 1;
    pthread_mutex_lock(&results_lock);
    for (u32 i = nreleases; i-- && !releases[i].gate;) releases[i].gate = gate;
    pthread_mutex_unlock(&results_lock);
    u32 why = g_mtl.why;
    mt_submit(0);
    g_mtl.why = why;
}
void mt_release_drain(void) {
    if (landing) return;
    landing = 1;
    g_mtl.stat.release_drains++;
    u32 why = g_mtl.why;
    mt_release_gate();
    mt_why(why);
    mt_finish();
    mt_results_done(g_mtl.submits);
    landing = 0;
}
static void queue(const MtRelease* r);
void mt_release(u64 address, const void* data, u32 length, u32 id) {
    MtRelease r = {.address = address, .id = id, .length = length};
    if (length > sizeof r.data) {
        mt_release_drain();
        gmem_write(address, data, length);
        return;
    }
    if (length) memcpy(r.data, data, length);
    queue(&r);
}
void mt_release_samples(u64 address, u32 length, u64 ticks, u32 counter, u32 generation, u32 end, u64 base) {
    MtRelease r = {.address = address,
                   .length = length,
                   .samples = 1,
                   .counter = counter,
                   .generation = generation,
                   .end = end,
                   .base = base};
    snx_st_le64(r.data + 8, ticks);
    queue(&r);
}
static void queue(const MtRelease* release) {
    MtRelease r = *release;
    g_mtl.stat.releases++;
    pthread_mutex_lock(&results_lock);
    int full = nreleases == MT_RELEASES;
    pthread_mutex_unlock(&results_lock);
    if (full) mt_release_drain();
    pthread_mutex_lock(&results_lock);
    releases[nreleases++] = r;
    results_count();
    __atomic_store_n(&g_gpu_releases, (int)nreleases, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&results_lock);
    if (g_mtl.old & 16) mt_release_drain();
}
/* results_lock held: 1 when a queued release writes into the range, 2 when one of them has no payload yet */
static int release_over(u64 address, u64 size) {
    int over = 0;
    for (u32 i = 0; i < nreleases; i++)
        if (releases[i].length && address < releases[i].address + releases[i].length &&
            releases[i].address < address + size) {
            if (releases[i].samples) return 2;
            over = 1;
        }
    return over;
}
static int pending_over(u64 address, u64 size);
/* full: address is a guest CPU range; otherwise it is a GPU virtual range. No byte is read here. */
int mt_mapping_overlap(u64 gva, u64 length, u64 address, u64 size, int full) {
    if (!length || !size) return 0;
    if (!full) return gva <= address ? address - gva < length : gva - address < size;
    while (length) {
        u64 cpu = 0, n = gmmu_run(gva, length, &cpu);
        if (n) {
            if (cpu <= address ? address - cpu < n : cpu - address < size) return 1;
        } else {
            n = 4096 - (gva & 4095);
            if (n > length) n = length;
        }
        gva += n;
        length -= n;
    }
    return 0;
}
int mt_mapping_results(u64 address, u64 size, int full) {
    if (!__atomic_load_n(&results_any, __ATOMIC_ACQUIRE)) return 0;
    int hit = 0;
    pthread_mutex_lock(&results_lock);
    for (u32 i = 0; i < npending && !hit; i++)
        hit = mt_mapping_overlap(pending[i].address, pending[i].size, address, size, full);
    for (u32 i = 0; i < nreleases && !hit; i++)
        if (releases[i].length) hit = mt_mapping_overlap(releases[i].address, releases[i].length, address, size, full);
    pthread_mutex_unlock(&results_lock);
    return hit;
}
static int intersection(u64 a, u64 n, u64 b, u64 m, u64* source, u64* destination, u64* bytes);
int mt_release_read(u64 address, void* destination, u64 size) {
    pthread_mutex_lock(&results_lock);
    int over = release_over(address, size);
    if (over == 1 && pending_over(address, size)) over = 2;
    if (over == 1) {
        /* The payloads are known: the stream reads past the releases without waiting for the GPU. */
        gmem_read_raw(address, destination, size);
        for (u32 i = 0; i < nreleases; i++) {
            const MtRelease* r = &releases[i];
            if (!r->length || !(address < r->address + r->length && r->address < address + size)) continue;
            u64 lo = address > r->address ? address : r->address;
            u64 hi = address + size < r->address + r->length ? address + size : r->address + r->length;
            memcpy((u8*)destination + (lo - address), r->data + (lo - r->address), hi - lo);
        }
    }
    pthread_mutex_unlock(&results_lock);
    return over == 0 ? 0 : over == 1 ? 1 : -1;
}
void mt_land_over(u64 address, u64 size) {
    pthread_mutex_lock(&results_lock);
    int over = pending_over(address, size);
    pthread_mutex_unlock(&results_lock);
    if (over) mt_land();
}
void mt_release_need(u64 address, u64 size) {
    pthread_mutex_lock(&results_lock);
    int over = release_over(address, size);
    pthread_mutex_unlock(&results_lock);
    if (over) mt_release_drain();
}
static int intersection(u64 a, u64 n, u64 b, u64 m, u64* source, u64* destination, u64* bytes) {
    u64 first = a, last = b;
    if (!(a < b + m && b < a + n)) {
        u8* pa = gmem_host(a, n);
        u8* pb = gmem_host(b, m);
        if (!pa || !pb) return 0;
        first = (u64)(uintptr_t)pa;
        last = (u64)(uintptr_t)pb;
    }
    if (first >= last + m || last >= first + n) return 0;
    u64 lo = first > last ? first : last, hi = first + n < last + m ? first + n : last + m;
    *source = lo - last;
    *destination = lo - first;
    *bytes = hi - lo;
    return 1;
}
int mt_mem_pending(u64 address, u64 size) {
    if (!__atomic_load_n(&results_any, __ATOMIC_ACQUIRE)) return 0;
    pthread_mutex_lock(&results_lock);
    int result = release_over(address, size);
    for (u32 i = 0; i < npending && !result; i++) {
        u64 from, to, n;
        result = intersection(address, size, pending[i].address, pending[i].size, &from, &to, &n);
    }
    pthread_mutex_unlock(&results_lock);
    return result;
}
static int pending_over(u64 address, u64 size) {
    for (u32 i = 0; i < npending; i++) {
        u64 from, to, n;
        if (intersection(address, size, pending[i].address, pending[i].size, &from, &to, &n)) return 1;
    }
    return 0;
}
void mt_guest_copy(u64 address, MtBuffer destination, u64 size) {
    /* Snapshot unchanged guest bytes on the CPU, then overlay pending GPU results in submission order. The buffers
       stay on the GPU between dependent draws; only an actual guest read or fence needs a host wait/readback.
       A completion handler can land a result at any time, so the snapshot and the overlay see one state. */
    u64 t0 = plat_ns();
    pthread_mutex_lock(&results_lock);
    if (!pending_over(address, size)) {
        gmem_read_raw(address, destination.bytes, size);
        pthread_mutex_unlock(&results_lock);
        g_mtl.stat.copy_ns += plat_ns() - t0;
        return;
    }
    pthread_mutex_unlock(&results_lock);
    mt_end();
    mt_command();
    pthread_mutex_lock(&results_lock);
    gmem_read_raw(address, destination.bytes, size);
    id<MTLBlitCommandEncoder> encoder = nil;
    for (u32 i = 0; i < npending; i++) {
        u64 from, to, n;
        if (!intersection(address, size, pending[i].address, pending[i].size, &from, &to, &n)) continue;
        if (!encoder) encoder = [mt_command() blitCommandEncoder];
        g_mtl.stat.pending_overlays++;
        [encoder copyFromBuffer:pending[i].data.buffer
                   sourceOffset:pending[i].data.offset + from
                       toBuffer:destination.buffer
              destinationOffset:destination.offset + to
                           size:n];
    }
    if (encoder) [encoder endEncoding];
    pthread_mutex_unlock(&results_lock);
    g_mtl.stat.copy_ns += plat_ns() - t0;
}
static u64 retained_bytes(void) {
    u64 bytes = 0;
    for (u32 i = 0; i < npending; i++) {
        int seen = 0;
        for (u32 j = 0; j < i; j++)
            if (pending[j].data.buffer == pending[i].data.buffer) {
                seen = 1;
                break;
            }
        if (!seen) bytes += pending[i].data.buffer.length;
    }
    return bytes;
}
static void resource(MtBindings* out, id<MTLResource> r, MTLResourceUsage usage) {
    if (!r) return;
    for (u32 i = 0; i < out->count; i++)
        if (out->resources[i] == r) {
            out->usage[i] |= usage;
            return;
        }
    if (out->count == 160) fatal("Metal resource table exhausted");
    out->resources[out->count] = [[r retain] autorelease];
    out->usage[out->count++] = usage;
}
static void buffer(MtBindings* out, MtShader* sh, u32 binding, MtBuffer b, int write) {
    if (!sh->active[binding]) return;
    [sh->arguments setBuffer:b.buffer offset:b.offset atIndex:2 * binding];
    resource(out, b.buffer, MTLResourceUsageRead | (write ? MTLResourceUsageWrite : 0));
}
static MtBuffer constant(const DsState* ds, const DispatchState* dx, int stage, u32 bank, u32 n) {
    DsCbBlock in = dx ? dx_cb_inline(dx, bank) : ds_cb_inline(ds, stage, bank);
    u64 a = dx ? dx->cb_addr[bank] : ds->bind.cb_addr[stage][bank];
    u32 size = dx ? dx->cb_size[bank] : ds->bind.cb_size[stage][bank];
    if (!size) size = 65536;
    MtBuffer b = mt_upload(n, 256);
    g_mtl.stat.constant_bytes += n;
    /* Only the bytes that the bank does not give are zeroed. */
    u32 have = in.bytes ? (n < in.size ? n : (u32)in.size) : a ? (n < size ? n : size) : 0;
    if (in.bytes)
        memcpy(b.bytes, in.bytes, have);
    else if (a && gmem_read(a, b.bytes, have)) {
        memset(b.bytes, 0, have);
        gmem_read(a, b.bytes, have);
    }
    memset(b.bytes + have, 0, n - have);
    return b;
}
static u32 word(const DsState* ds, const DispatchState* dx, int stage, u32 bank, u32 offset) {
    if (bank >= (dx ? DX_CBUFS : DS_CBUFS)) return 0;
    DsCbBlock in = dx ? dx_cb_inline(dx, bank) : ds_cb_inline(ds, stage, bank);
    if (in.bytes) return ds_inline_word(in, offset);
    u64 a = dx ? dx->cb_addr[bank] : ds->bind.cb_addr[stage][bank];
    u32 size = dx ? dx->cb_size[bank] : ds->bind.cb_size[stage][bank];
    return a && offset < (size ? size : 65536) ? gmem_r32(a + offset) : 0;
}
int mt_texture_descriptor(const DsState* ds, const DispatchState* dx, int stage, const ShTex* tex, u32 tic[8],
                          u32 tsc[8]) {
    u32 bank = tex->bindless ? tex->bl_cbuf : dx ? dx->tex_bank : ds->bind.tex_bank;
    u32 handle = word(ds, dx, stage, bank, tex->cbuf_off * 4);
    if (tex->bl2)
        handle |= tex->bl2_cbuf == SH_HANDLE_IMM ? tex->bl2_off : word(ds, dx, stage, tex->bl2_cbuf, tex->bl2_off * 4);
    u32 ti = handle & 0xfffff, si = handle >> 20;
    u64 tp = dx ? dx->tex_pool : ds->bind.tex_pool, sp = dx ? dx->smp_pool : ds->bind.smp_pool;
    if ((dx ? dx->smp_mode : ds->bind.smp_mode)) si = ti;
    memset(tic, 0, 32);
    memset(tsc, 0, 32);
    if (!tp || ti > (dx ? dx->tex_max : ds->bind.tex_max)) return 0;
    gmem_read(tp + (u64)ti * 32, tic, 32);
    if (sp && si <= (dx ? dx->smp_max : ds->bind.smp_max)) gmem_read(sp + (u64)si * 32, tsc, 32);
    return tic[1] || (tic[2] & 0xffff);
}
static MTLSamplerAddressMode wrap(u32 w) {
    static const MTLSamplerAddressMode modes[] = {MTLSamplerAddressModeRepeat,
                                                  MTLSamplerAddressModeMirrorRepeat,
                                                  MTLSamplerAddressModeClampToEdge,
                                                  MTLSamplerAddressModeClampToBorderColor,
                                                  MTLSamplerAddressModeClampToEdge,
                                                  MTLSamplerAddressModeMirrorClampToEdge,
                                                  MTLSamplerAddressModeClampToBorderColor,
                                                  MTLSamplerAddressModeMirrorClampToEdge};
    return modes[w & 7];
}
static id<MTLSamplerState> sampler(const u32 tsc[8], int shadow, int integer) {
    static struct {
        u32 key[8];
        int shadow, integer;
        id<MTLSamplerState> state;
        u64 used;
    } cache[128];
    u32 slot = 0;
    for (u32 i = 0; i < 128; i++) {
        if (cache[i].state && cache[i].shadow == shadow && cache[i].integer == integer &&
            !memcmp(tsc, cache[i].key, 32)) {
            cache[i].used = ++g_mtl.serial;
            return cache[i].state;
        }
        if (!cache[i].state || cache[i].used < cache[slot].used) slot = i;
    }
    TscFields f;
    tsc_decode(tsc, &f);
    /* Metal has no minimum or maximum reduction. The texels are averaged, as on a Vulkan device without it. */
    if (f.reduction) LOG_LIMIT(1, "metal: sampler reduction %u is not available: the texels are averaged\n", f.reduction);
    MTLSamplerDescriptor* d = [[MTLSamplerDescriptor alloc] init];
    if (f.lod_bias) {
        if (@available(macOS 26.0, *))
            d.lodBias = fmaxf(-16.f, fminf(15.99f, (float)f.lod_bias / 256.f));
        else
            LOG_LIMIT(1, "metal: sampler LOD bias needs macOS 26: it is not applied\n");
    }
    d.supportArgumentBuffers = YES;
    d.minFilter = !integer && f.min == 2 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    d.magFilter = !integer && f.mag == 2 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    d.mipFilter = f.mip == 3   ? MTLSamplerMipFilterLinear
                  : f.mip == 2 ? MTLSamplerMipFilterNearest
                               : MTLSamplerMipFilterNotMipmapped;
    d.sAddressMode = wrap(f.wrap_u);
    d.tAddressMode = wrap(f.wrap_v);
    d.rAddressMode = wrap(f.wrap_p);
    d.compareFunction = shadow ? ((tsc[0] & (1u << 9)) ? (MTLCompareFunction)f.compare_op : MTLCompareFunctionLessEqual)
                               : MTLCompareFunctionNever;
    d.lodMinClamp = (float)f.min_lod / 256;
    d.lodMaxClamp = (float)f.max_lod / 256;
    static const u32 aniso[] = {1, 2, 4, 6, 8, 10, 12, 16};
    d.maxAnisotropy = integer ? 1 : aniso[f.anisotropy];
    id<MTLSamplerState> state = [g_mtl.device newSamplerStateWithDescriptor:d];
    [d release];
    [cache[slot].state release];
    memcpy(cache[slot].key, tsc, 32);
    cache[slot].state = state;
    cache[slot].shadow = shadow;
    cache[slot].integer = integer;
    cache[slot].used = ++g_mtl.serial;
    return state;
}
MtBindings mt_bind(MtShader* sh, const DsState* ds, const DispatchState* dx) {
    MtBindings out = {0};
    if (!sh->arguments) return out;
    out.arguments = mt_upload(sh->arguments.encodedLength, 256);
    memset(out.arguments.bytes, 0, sh->arguments.encodedLength);
    [sh->arguments setArgumentBuffer:out.arguments.buffer offset:out.arguments.offset];
    int stage = sh->stage == ST_FS ? 4 : 0;
    for (u32 i = 0; i < (dx ? DX_CBUFS : DS_CBUFS); i++)
        if (sh->active[SNX_VKB_CB + i]) {
            u32 n = sh->info.cbuf_max[i];
            if (n < 16) n = 16;
            if (n > 65536) n = 65536;
            buffer(&out, sh, SNX_VKB_CB + i, constant(ds, dx, stage, i, n), 0);
        }
    for (int i = 0; i < sh->info.ngbuf; i++)
        if (sh->active[SNX_VKB_SSBO + i]) {
            u32 desc = sh->info.gbuf_cbuf_off[i], bank = SH_GBUF_BANK(desc), off = SH_GBUF_OFFSET(desc);
            u64 a = word(ds, dx, stage, bank, off) | (u64)word(ds, dx, stage, bank, off + 4) << 32;
            u64 size = sh->stage == ST_VS && desc == 0xb0 ? 16 : word(ds, dx, stage, bank, off + 8);
            if (!shader_gbuf_sized(sh->stage, desc) && desc != 0xb0) {
                u64 cpu = 0;
                size = a ? gmmu_run(a, 16u << 20, &cpu) & ~3ull : 0;
            }
            if (!size) size = 16;
            if (size > 16u << 20) size = 16u << 20;
            size = (size + 3) & ~3ull;
            int write = !!(sh->info.gbuf_wmask & (1u << i));
            MtBuffer b = write ? mt_guest(a, size) : mt_guest_shared(a, size);
            g_mtl.stat.storage_bytes += size;
            buffer(&out, sh, SNX_VKB_SSBO + i, b, write);
            if (write && a) {
                u32 n = out.nwrites++;
                out.writes[n].data = b;
                out.writes[n].address = a;
                out.writes[n].size = size;
            }
        }
    if (sh->active[SNX_VKB_SMAP]) {
        MtBuffer b = mt_upload(48 * 4, 256);
        memset(b.bytes, 0xff, 48 * 4);
        buffer(&out, sh, SNX_VKB_SMAP, b, 0);
    }
    if (sh->active[SNX_VKB_RS]) {
        MtBuffer b = mt_upload(16, 256);
        float scale[4] = {1, 1, 1, 1};
        memcpy(b.bytes, scale, 16);
        buffer(&out, sh, SNX_VKB_RS, b, 0);
    }
    for (int i = 0; i < sh->info.ntex; i++) {
        const ShTex* t = &sh->info.tex[i];
        if (t->flags & SNX_TEX_INDEXED) fatal("Metal indexed texture arrays need argument table lowering");
        if (!sh->active[SNX_VKB_TEX + i]) continue;
        u32 tic[8], tsc[8];
        if (!mt_texture_descriptor(ds, dx, stage, t, tic, tsc))
            fatal("Metal shader uses an unbound texture slot %d", i);
        MtSurface* image = mt_texture(tic);
        id<MTLTexture> view = mt_sample_view(ds, image, tic, tsc);
        [sh->arguments setTexture:view atIndex:2 * (SNX_VKB_TEX + i)];
        int shadow = t->shadow && !(sh->info.tex_dc_color_mask & (1ull << i));
        id<MTLSamplerState> state = sampler(tsc, shadow, image->format.integer);
        if (g_mtl.dump) {
            TscFields sf;
            tsc_decode(tsc, &sf);
            LOG("mtdump: stage %d texture %d: %llx %ux%u levels %u key %x tic %08x %s dirty %d clear %u revision %llu, "
                "view %s, shadow %d (program %d) compare on %u op %u, filter %u/%u\n",
                sh->stage, i, (unsigned long long)image->address, image->width, image->height, image->levels, image->key,
                tic[0], image->target ? "target" : "texture", image->dirty, image->clear,
                (unsigned long long)image->revision, view == image->texture ? "direct" : "other", shadow, t->shadow,
                (tsc[0] >> 9) & 1, sf.compare_op, sf.min, sf.mag);
        }
        out.samplers[out.nsamplers++] = [[state retain] autorelease];
        [sh->arguments setSamplerState:state atIndex:2 * (SNX_VKB_TEX + i) + 1];
        resource(&out, view, MTLResourceUsageRead);
    }
    if (sh->info.nimg) fatal("Metal storage images need format-aware views");
    return out;
}
void mt_bind_use(MtBindings* b, id encoder, int stage) {
    for (u32 i = 0; i < b->nsamplers; i++) mt_hold(b->samplers[i]);
    if (b->arguments.buffer) {
        if (stage == ST_CS)
            [(id<MTLComputeCommandEncoder>)encoder setBuffer:b->arguments.buffer
                                                      offset:b->arguments.offset
                                                     atIndex:MTL_ARGUMENT_INDEX];
        else if (stage == ST_FS)
            [(id<MTLRenderCommandEncoder>)encoder setFragmentBuffer:b->arguments.buffer
                                                             offset:b->arguments.offset
                                                            atIndex:MTL_ARGUMENT_INDEX];
        else
            [(id<MTLRenderCommandEncoder>)encoder setVertexBuffer:b->arguments.buffer
                                                           offset:b->arguments.offset
                                                          atIndex:MTL_ARGUMENT_INDEX];
    }
    for (u32 i = 0; i < b->count; i++) {
        if (stage == ST_CS)
            [(id<MTLComputeCommandEncoder>)encoder useResource:b->resources[i] usage:b->usage[i]];
        else
            [(id<MTLRenderCommandEncoder>)encoder
                useResource:b->resources[i]
                      usage:b->usage[i]
                     stages:stage == ST_FS ? MTLRenderStageFragment : MTLRenderStageVertex];
    }
}

void mt_bind_written(MtBindings* b, int compute) {
    /* Each result stays its own entry, in submission order: a handler lands the ones its submission holds. */
    for (u32 i = 0; i < b->nwrites; i++) {
        pthread_mutex_lock(&results_lock);
        int full = npending == 128;
        pthread_mutex_unlock(&results_lock);
        if (full) mt_land();
        pthread_mutex_lock(&results_lock);
        [b->writes[i].data.buffer retain];
        pending[npending].data = b->writes[i].data;
        pending[npending].address = b->writes[i].address;
        pending[npending].size = b->writes[i].size;
        pending[npending].serial = g_mtl.submits + 1;
        npending++;
        results_count();
        if (compute)
            g_cs_any = 1;
        else
            g_gfx_any = 1;
        pthread_mutex_unlock(&results_lock);
    }
    if (!b->nwrites) return;
    /* Bound retained upload pages across many independent storage ranges, not just each command-buffer batch. */
    pthread_mutex_lock(&results_lock);
    u64 retained = retained_bytes();
    pthread_mutex_unlock(&results_lock);
    if (retained > 64u << 20) mt_land();
}
