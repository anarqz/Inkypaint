/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* vk_gpu_profile=1: where the GPU's time goes. A scene can be bound by the GPU while every CPU thread idles (one
   game's lookout ran at 6 frames a second with the GPU 91% busy and no thread past 20%), and the CPU's profilers can't
   say which work it is. Each rendering pass of the frame's command buffers gets a timestamp at its start and its end,
   with its first color target (or its depth target), its draws, and what was recorded between it and the pass before
   (copies by kind and bytes, barriers, dispatches: record.c counts them). When the frame's work is done
   (frame_recycle) the times are read, and every 10 s (a slow scene takes minutes for 600 presents) the log gets the
   frame's span, the time in passes, the time in the gaps between them by what they held, and the targets that took the
   most. That is how 955 MB of buffer copies a frame between passes were found. Off, it costs a branch at each pass.

   The graphics queue's idle time comes with it. Every command buffer gets a timestamp at its start and its end, with
   the CPU's time (CLOCK_MONOTONIC) of its submit and why cmd.c submitted it. The device's clock is put next to the
   CPU's with VK_EXT_calibrated_timestamps (Windows has no CLOCK_MONOTONIC: the performance counter there, plat_ns's
   clock). Then the time between the end of one submission and the start of the next splits into the time before the
   CPU submitted the next one (the GPU had nothing to do) and the time after it (a semaphore wait, the recording
   thread). The first part goes by what the CPU did: it waited for the submission that ended (a finish, a readback, a
   release's gate: a round trip), it was between frames (after the present's submission), or it recorded slower than
   the GPU ran.

   The stats box (settings.txt's stats) takes only the command buffers' timestamps, and their sum: the graphics queue's
   busy time, from the slot's results read at its reuse like the rest. Off with the profile off too, nothing is written
   or read. */
#include <stdlib.h>
#include <string.h>
#include "nx/gpu/vk/gpuprof_setting.h"
#include "nx/gpu/vk/vk.h"
#include "nx/runtime/inkypaint_graphics.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"

#define GP_QUERIES 16384 /* timestamps per frame slot: two per pass, two per dispatch */
#define GP_DISP    4096  /* dispatches timed per frame slot */
/* Apple's timestamp sample buffer accepts at most 32768 bytes (4096 uint64 timestamps). A bigger pool makes
   MoltenVK fall back to emulated timestamps, which cannot measure the work within a rendering pass. */
static u32 query_count(void) { return g_vk.is_moltenvk ? 4096 : GP_QUERIES; }
#define GP_KEYS    1024 /* targets summed over 600 presents */

typedef struct {
    u64 gva;
    u32 w, h, fmt, draws;
    u32 xfers, barriers, dispatches; /* recorded since the pass before it ended: what the gap before it holds */
    u32 kind[3];
    u64 bytes;
    u16 q0, q1; /* the Tracy query ids its begin and end went out with, 0 when it emitted none */
    u64 ep; /* the connection the begin went out on: an end or a time from another one is dropped */
    u32 qi; /* its begin's timestamp in the slot's pool, its end's the one after */
    u64 vs, fs; /* vk_gpu_profile=2: the programs of its one draw */
    u32 aw, ah; /* the area its commands wrote, 0 when unknown */
    u32 count, instances;
} GpPass;
#define GP_SUBS 512 /* submissions per frame slot: cmd.c's slots take at most 128 */
typedef struct {
    u32 q0, q1; /* its begin's and its end's timestamps, q1 0 while it is not submitted */
    /* what it holds: passes, dispatches and copies recorded into it, the counts at its begin until its end */
    u32 passes, dispatches;
    u64 xfers;
    u64 cpu;    /* CLOCK_MONOTONIC at its submit */
    u64 value;  /* its value on the graphics timeline */
    int why;    /* VK_SUB_* */
    /* the command buffer its begin went in: an end skipped while timing was off (stats turned off and on again
       within a slot's use) must not close it with a later buffer's end */
    VkCommandBuffer cb;
} GpSub;
typedef struct {
    VkQueryPool pool;
    u32 used; /* timestamps written in this slot since its reset */
    int reset; /* the reset is recorded for this use of the slot */
    u32 npass, nsub, ndisp;
    GpPass pass[GP_QUERIES / 2];
    GpSub sub[GP_SUBS];
    struct {
        u32 qi;   /* its begin's timestamp, its end's the one after */
        u32 kind; /* VK_OP_* */
        u64 key, bytes;
    } disp[GP_DISP];
} GpSlot;
typedef struct {
    u64 gva;
    u32 w, h, fmt;
    u64 ns, passes, draws;
    u32 aw, ah; /* maximum known scissor bounds, measured from the image origin */
    u64 area_unknown;
} GpKey;

static int g_on = -1;
/* vk_gpu_profile=2: the draws by their programs, summed until the report */
#define GP_PROGS 4096
typedef struct {
    u64 vs, fs, ns, draws, verts;
    u32 w, h;
} GpProg;
static GpProg g_prog[GP_PROGS];
static u64 g_draw_vs, g_draw_fs;
static u32 g_draw_count, g_draw_inst;
static GpSlot* g_slot[VK_FRAMES];
static GpKey g_key[GP_KEYS];
static u64 g_pass_ns, g_span_ns, g_frames, g_lost;
static u64 g_draws_at_begin;
/* the gaps between passes by what was recorded in them: dispatches, else copies, else barriers, else nothing (the
   GPU waiting for the next submission or a semaphore) */
static const char* const g_gap_name[4] = {"with dispatches", "with copies", "with barriers only", "with nothing"};
/* the same gaps and idle sums as plots, for a --tracy run whose vk_gpu_profile leaves the log lines out */
static const char* const g_gap_plot[4] = {"gpu gap: dispatches", "gpu gap: copies", "gpu gap: barriers",
                                          "gpu gap: nothing"};
static u64 g_gap_ns[4], g_gaps[4];
static u64 g_x_at_end, g_b_at_end, g_d_at_end, g_k_at_end[3], g_bytes_at_end;
/* the copy gaps by their mix: buffer copies only, with buffer-image copies, with image copies or blits */
static const char* const g_mix_name[3] = {"buffer copies only", "with buffer-image copies", "with image copies"};
static u64 g_mix_ns[3], g_mixes[3], g_mix_bytes[3], g_mix_n[3];
static int g_in_pass;
static int g_dead; /* the query pool was refused once: stop asking */
/* vk_gpuprof_busy_ns's sum, and the device's tick at the latest end counted in it while the slot uses read follow one
   another (ended) */
static struct {
    u64 ns, end;
    int ended;
} g_stats_busy;
u64 g_vk_timestamps;
/* the graphics queue's idle time between submissions, summed until the report: VK_SUB_* by what the CPU did */
enum { IDLE_WAITED, IDLE_FRAME, IDLE_RECORDING, IDLE_QUEUED, IDLE_N };
static const char* const g_idle_name[IDLE_N] = {
    "the CPU waited for the submission that ended (a round trip)", "the CPU between frames (after a present)",
    "the CPU still recording the next one", "submitted, not started (semaphores, the recording thread)"};
static const char* const g_idle_plot[IDLE_N] = {"gpu idle: waited", "gpu idle: frame", "gpu idle: recording",
                                                "gpu idle: queued"};
static u64 g_idle_ns[IDLE_N], g_idles[IDLE_N], g_busy_ns, g_subs, g_sub_why[VK_SUB_N];
static u64 g_round_ns[VK_WAIT_N]; /* IDLE_WAITED by the kind of the CPU's wait */
/* The busy time by what the submissions held: rendering passes, else dispatches, else copies, else nothing. Most of
   one game's submissions held no pass, so the passes' times said nothing of most of the GPU's */
enum { HOLD_PASSES, HOLD_DISPATCHES, HOLD_COPIES, HOLD_NOTHING, HOLD_N };
static const char* const g_hold_name[HOLD_N] = {"rendering passes", "dispatches and no pass", "copies only", "nothing"};
static u64 g_hold_ns[HOLD_N], g_holds[HOLD_N];
/* The dispatches recorded into the frame's command buffers, timed each, summed by tag (vk_gpuprof_tag) */
#define GP_DKEYS 512
typedef struct {
    u64 key, ns, n, bytes;
    u32 kind;
} GpDKey;
static GpDKey g_dkey[GP_DKEYS];
static u64 g_disp_ns, g_disps;
static VkCommandBuffer g_cur_cb;  /* the frame's command buffer being recorded, between cb_begin and cb_end */
static u64 g_tag, g_dispatched;   /* the next dispatch's tag, and the dispatches recorded into g_cur_cb */
static u64 g_last_end;            /* CLOCK_MONOTONIC of the last submission's end, 0 none */
static int g_prev_why, g_prev_kind; /* that submission's VK_SUB_*, and the CPU's wait for it (VK_WAIT_* + 1, 0 none) */
static u64 g_t0;        /* the report window's start (plat_ns) */
/* the CPU's clock the idle times are on, CLOCK_MONOTONIC (0 where there is none) or the performance counter's */
static u64 gp_host_ns(void) { return g_vk.has_calibrated_qpc ? plat_ns() : plat_monotonic_ns(); }
static u32 g_present0; /* and g_vk_present then */
/* the timeline values the CPU waited for, with the kind of wait (VK_WAIT_* + 1), by value modulo the ring */
#define GP_WAITS 1024
static struct {
    u64 value;
    int kind;
} g_waited[GP_WAITS];

#if defined(SNX_TRACY)
/* Tracy's GPU track: the passes as zones on the GPU's clock, their timestamps read back with the frame's results,
   the emissions themselves in the platform layer (tracy.c). A profiling run asks for them: the setting, or the
   client being up. A new connection's server re-anchors at the replayed context's original pair, so the caller's
   CPU delta is measured from that pair again (SnxTracyGpuCal). */
static SnxTracyGpuCal g_cal; /* the announcement's anchor, and the connection it belongs to */
#endif

int vk_gpuprof_calibrated(void) {
    return g_vk.has_calibrated_host && g_vk.props.limits.timestampComputeAndGraphics;
}

static int gp_on(void) {
    if (g_on < 0) {
        char say[640];
        g_on = vk_gpuprof_setting(g_settings.gpu_profile, g_vk.props.limits.timestampComputeAndGraphics,
                                  g_vk.has_portability, g_vk.props.deviceName, say, sizeof say);
        if (say[0]) WARN("%s\n", say);
    }
    if (g_dead) return 0;
#if defined(SNX_TRACY)
    /* The client's track without the setting. Attached, not merely started: on-demand Tracy drops the GPU events
       of a client no server has connected to, so a --tracy run waiting for a GUI would otherwise pay a query pool
       reset and two timestamps for every pass, a read-back at each recycle, and keep none of it. */
    if (snx_tracy_attached()) return g_vk.props.limits.timestampComputeAndGraphics;
#endif
    return g_on;
}
int vk_gpuprof_timed(void) { return g_vk.gfx_timestamp_bits && !g_dead; }
u64 vk_gpuprof_busy_ns(void) { return __atomic_load_n(&g_stats_busy.ns, __ATOMIC_RELAXED); }
/* the frame's command buffers timed: for the profile (gp_on), or for the stats box, which shows */
static int gp_timed(void) {
    /* dynamic resolution needs each frame's GPU time too (inkypaint_graphics_gpu_time) */
    return gp_on() || ((__atomic_load_n(&g_settings.stats, __ATOMIC_RELAXED) ||
                        (g_settings.dynamic_resolution && inkypaint_graphics_engine_scale())) &&
                       vk_gpuprof_timed());
}
/* a timestamp into the slot's pool, counted */
static void gp_stamp(VkCommandBuffer cb, VkPipelineStageFlags2 stage, VkQueryPool pool, u32 query) {
    rec_CmdWriteTimestamp2(cb, stage, pool, query);
    g_vk_timestamps++;
}
static GpSlot* gp_slot(void) {
    u32 s = vk_frame_slot();
    if (!g_slot[s]) {
        VkQueryPoolCreateInfo qi = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = query_count()};
        GpSlot* g = calloc(1, sizeof *g);
        if (!g || !VK_OK(vkCreateQueryPool(g_vk.dev, &qi, NULL, &g->pool))) {
            free(g);
            g_dead = 1;
            return NULL;
        }
        g_slot[s] = g;
    }
    return g_slot[s];
}
/* the slot's pool while on, reset by cb if this is its first use since the slot was recycled: outside any pass */
static GpSlot* gp_slot_reset(VkCommandBuffer cb, int on) {
    GpSlot* g;
    if (!on || !(g = gp_slot())) return NULL;
    if (!g->reset) {
        rec_CmdResetQueryPool(cb, g->pool, 0, query_count());
        g->reset = 1;
        g->used = g->npass = g->nsub = g->ndisp = 0;
    }
    return g;
}
/* a command buffer of the frame begun (cmd.c's vk_cmd) */
void vk_gpuprof_cb_begin(VkCommandBuffer cb) {
    GpSlot* g = gp_slot_reset(cb, gp_timed());
    if (!g) return;
    if (g->used + 1 > query_count() || g->nsub >= GP_SUBS) {
        g_lost++;
        return;
    }
    g->sub[g->nsub] =
        (GpSub){.q0 = g->used, .passes = g->npass, .dispatches = (u32)g_dispatched, .xfers = g_rec_xfers, .cb = cb};
    gp_stamp(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, g->pool, g->used++);
    g->nsub++;
    g_cur_cb = cb;
}
/* the command buffer ends: submitted for why (VK_SUB_*) as the timeline's value */
void vk_gpuprof_cb_end(VkCommandBuffer cb, int why, u64 value) {
    GpSlot* g = gp_timed() ? g_slot[vk_frame_slot()] : NULL;
    GpSub* s;
    if (!g || !g->reset || !g->nsub || (s = &g->sub[g->nsub - 1])->q1 || s->cb != cb) return;
    if (g->used + 1 > query_count()) {
        g_lost++;
        g->nsub--; /* no end: its begin is never read */
        return;
    }
    s->q1 = g->used;
    s->passes = g->npass - s->passes;
    s->dispatches = (u32)g_dispatched - s->dispatches;
    s->xfers = g_rec_xfers - s->xfers;
    g_cur_cb = VK_NULL_HANDLE;
    s->cpu = gp_host_ns();
    s->value = value;
    s->why = why;
    gp_stamp(cb, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, g->pool, g->used++);
}
void vk_gpuprof_tag(u64 key) { g_tag = key; }
int vk_gpuprof_profiled(VkCommandBuffer cb) { return cb && cb == g_cur_cb; }
int vk_gpuprof_op_begin(VkCommandBuffer cb, u32 kind, u64 key, u64 bytes) {
    if (cb != g_cur_cb || !cb) return 0; /* another queue's, or no frame command buffer is profiled */
    if (kind == VK_OP_DISPATCH) g_dispatched++;
    GpSlot* g = gp_slot_reset(cb, gp_on());
    if (!g) return 0;
    if (g->used + 2 > query_count() || g->ndisp >= GP_DISP) {
        g_lost++;
        return 0;
    }
    g->disp[g->ndisp].qi = g->used;
    g->disp[g->ndisp].kind = kind;
    g->disp[g->ndisp].key = key;
    g->disp[g->ndisp].bytes = bytes;
    rec_CmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, g->pool, g->used);
    g->used += 2;
    g->ndisp++;
    return 1;
}
void vk_gpuprof_op_end(VkCommandBuffer cb) {
    GpSlot* g = g_slot[vk_frame_slot()];
    rec_CmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, g->pool, g->disp[g->ndisp - 1].qi + 1);
}
int vk_gpuprof_dispatch_begin(VkCommandBuffer cb) {
    u64 key = g_tag;
    g_tag = 0;
    return vk_gpuprof_op_begin(cb, VK_OP_DISPATCH, key, 0);
}
void vk_gpuprof_dispatch_end(VkCommandBuffer cb) { vk_gpuprof_op_end(cb); }
const void* vk_gpuprof_base(void) { return (const void*)vk_gpuprof_tag; }
static GpDKey* gp_dkey(u32 kind, u64 key) {
    u64 h = key ^ (key >> 29) ^ kind;
    for (u32 i = 0; i < GP_DKEYS; i++) {
        GpDKey* k = &g_dkey[(h + i) & (GP_DKEYS - 1)];
        if (!k->n || (k->key == key && k->kind == kind)) {
            k->key = key;
            k->kind = kind;
            return k;
        }
    }
    return NULL;
}
/* the CPU waits for the timeline's value (kind: VK_WAIT_*) */
void vk_gpuprof_waited(u64 value, int kind) {
    if (g_on <= 0) return;
    g_waited[value % GP_WAITS].value = value;
    g_waited[value % GP_WAITS].kind = kind + 1;
}
/* before vkCmdBeginRendering, outside any pass */
void vk_gpuprof_pass_begin(VkCommandBuffer cb, const Surf* rt, const Surf* zt) {
    GpSlot* g = gp_slot_reset(cb, gp_on());
    if (!g) return;
    if (g->used + 2 > query_count() || g->npass >= GP_QUERIES / 2) {
        g_lost++;
        return;
    }
    const Surf* s = rt ? rt : zt;
    GpPass* p = &g->pass[g->npass];
    p->qi = g->used;
    /* Reserve both ends now: copies and dispatches can be hoisted in front of this held pass before it closes. */
    g->used += 2;
    p->gva = s ? s->gva : 0;
    p->w = s ? s->w : 0;
    p->h = s ? s->h : 0;
    p->fmt = s ? (u32)s->f.vk : 0;
    p->xfers = (u32)(g_rec_xfers - g_x_at_end);
    p->barriers = (u32)(g_rec_barriers - g_b_at_end);
    p->dispatches = (u32)(g_vk_dispatches - g_d_at_end);
    for (int i = 0; i < 3; i++) p->kind[i] = (u32)(g_rec_xfer_kind[i] - g_k_at_end[i]);
    p->bytes = g_rec_buf_bytes - g_bytes_at_end;
    gp_stamp(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, g->pool, p->qi);
    g_draws_at_begin = g_vk_drawn;
    g_in_pass = 1;
#if defined(SNX_TRACY)
    p->q0 = p->q1 = 0;
    if (snx_tracy_attached()) {
        char name[48] = "gpu pass";
        if (s) snprintf(name, sizeof name, "gpu pass %ux%u fmt %u", s->w, s->h, (u32)s->f.vk);
        p->q0 = snx_tracy_gpu_zone_begin(name, 0x3d8f4a, VK_GPU_CTX_GRAPHICS, &p->ep);
    }
#endif
}
static u64 g_first_vs, g_first_fs; /* the programs of the open pass's first draw */
static int g_have_first;
int vk_gpuprof_draw(u64 vs, u64 fs, u32 count, u32 instances) {
    if (g_on <= 0 || !g_in_pass) return 0;
    if (!g_have_first) {
        g_first_vs = vs;
        g_first_fs = fs;
        g_have_first = 1;
    }
    if (g_settings.gpu_profile != 2) return 0;
    g_draw_vs = vs;
    g_draw_fs = fs;
    g_draw_count = count;
    g_draw_inst = instances;
    return 1;
}
/* after vkCmdEndRendering */
void vk_gpuprof_pass_end(VkCommandBuffer cb) {
    GpSlot* g;
    GpPass* p;
    if (!g_in_pass) return;
    g_in_pass = 0;
    if (!(g = gp_slot())) return;
    p = &g->pass[g->npass];
    p->draws = (u32)(g_vk_drawn - g_draws_at_begin);
    p->vs = p->draws == 1 ? g_draw_vs : 0;
    p->fs = p->draws == 1 ? g_draw_fs : 0;
    if (p->draws != 1 && g_have_first) p->vs = g_first_vs, p->fs = g_first_fs; /* the first draw's, for the pass list */
    vk_rec_pass_area(&p->aw, &p->ah);
    g_have_first = 0;
    p->count = g_draw_count;
    p->instances = g_draw_inst;
    g_draw_vs = g_draw_fs = 0;
    gp_stamp(cb, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, g->pool, p->qi + 1);
    g->npass++;
    g_x_at_end = g_rec_xfers;
    g_b_at_end = g_rec_barriers;
    g_d_at_end = g_vk_dispatches;
    for (int i = 0; i < 3; i++) g_k_at_end[i] = g_rec_xfer_kind[i];
    g_bytes_at_end = g_rec_buf_bytes;
#if defined(SNX_TRACY)
    /* the end goes out whenever the begin did: a dropped pair never reaches the server apart */
    if (p->q0) p->q1 = snx_tracy_gpu_zone_end(p->q0, VK_GPU_CTX_GRAPHICS, p->ep);
#endif
}
static void gp_report(void);
/* the slot's submissions into the sums of busy and idle time, on the CPU's clock: one calibrated pair of the two clocks
   now puts the timestamps on it (they are a frame old at most, and the clocks drift by far less in that time) */
static void gp_idle(const GpSlot* g, const u64* ts, double period) {
    const int qpc = g_vk.has_calibrated_qpc;
    const VkCalibratedTimestampInfoEXT spec[2] = {
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, NULL, VK_TIME_DOMAIN_DEVICE_EXT},
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, NULL,
         qpc ? VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT : VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT}};
    u64 pair[2], deviation;
    if (!g->nsub || !(qpc || (g_vk.has_calibrated_host && g_vk.has_calibrated_mono)) ||
        !VK_OK(vkGetCalibratedTimestampsEXT(g_vk.dev, 2, spec, pair, &deviation)))
        return;
    if (qpc) pair[1] = plat_qpc_ns(pair[1]); /* counter ticks: plat_ns's nanoseconds */
    for (u32 i = 0; i < g->nsub; i++) {
        const GpSub* s = &g->sub[i];
        if (!s->q1) continue;
        /* the GPU's times on the CPU's clock: before the pair, as almost all are */
        u64 b = pair[1] - (u64)((double)(pair[0] - ts[s->q0]) * period);
        u64 e = pair[1] - (u64)((double)(pair[0] - ts[s->q1]) * period);
        if (e < b) e = b;
        {
            SNX_ZONE_V(z_span, "graphics GPU span", s->value);
            SNX_ZONE_TEXT(z_span, "producer=%llu begin=%llu end=%llu deviation=%llu why=%d",
                          (unsigned long long)s->cpu, (unsigned long long)b, (unsigned long long)e,
                          (unsigned long long)deviation, s->why);
        }
        g_busy_ns += e - b;
        int hold = s->passes ? HOLD_PASSES : s->dispatches ? HOLD_DISPATCHES : s->xfers ? HOLD_COPIES : HOLD_NOTHING;
        g_hold_ns[hold] += e - b;
        g_holds[hold]++;
        g_subs++;
        g_sub_why[s->why]++;
        if (g_last_end && b > g_last_end) {
            /* the GPU idled from the last submission's end to this one's start: before this one was submitted, as
               the CPU was busy, and after it */
            u64 cut = s->cpu < g_last_end ? g_last_end : s->cpu > b ? b : s->cpu;
            if (cut > g_last_end) {
                int c = g_prev_kind ? IDLE_WAITED : g_prev_why == VK_SUB_PRESENT ? IDLE_FRAME : IDLE_RECORDING;
                g_idle_ns[c] += cut - g_last_end;
                g_idles[c]++;
                if (g_prev_kind) g_round_ns[g_prev_kind - 1] += cut - g_last_end;
            }
            if (b > cut) {
                g_idle_ns[IDLE_QUEUED] += b - cut;
                g_idles[IDLE_QUEUED]++;
            }
        }
        if (e > g_last_end) g_last_end = e;
        g_prev_why = s->why;
        g_prev_kind = g_waited[s->value % GP_WAITS].value == s->value ? g_waited[s->value % GP_WAITS].kind : 0;
    }
}
static GpKey* gp_key(const GpPass* p) {
    u64 h = (p->gva >> 8) ^ ((u64)p->w << 40) ^ ((u64)p->h << 20) ^ p->fmt;
    for (u32 i = 0; i < GP_KEYS; i++) {
        GpKey* k = &g_key[(h + i) & (GP_KEYS - 1)];
        if (!k->passes) {
            k->gva = p->gva, k->w = p->w, k->h = p->h, k->fmt = p->fmt;
            return k;
        }
        if (k->gva == p->gva && k->w == p->w && k->h == p->h && k->fmt == p->fmt) return k;
    }
    return NULL;
}
/* to's ticks after from's, below 0 before it, within the graphics queue's valid bits: its counter may wrap */
static i64 gp_ticks(u64 from, u64 to) {
    u32 bits = g_vk.gfx_timestamp_bits;
    u64 mask = bits >= 64 ? ~0ull : (1ull << bits) - 1, d = (to - from) & mask;
    return d > mask / 2 ? -(i64)((from - to) & mask) : (i64)d;
}
/* The graphics queue's busy time in the slot's submissions, into g_stats_busy.ns: the union of their spans from begin
   to end, on the whole timeline. A command buffer's begin is written once the queue reaches it, which may be before
   the one before it ended, in this frame or the last (the slots are read in the order they were used): only what runs
   past the latest end counted is added. The gaps between them, the GPU waiting for the CPU, are left out */
static u64 gp_busy(const GpSlot* g, const u64* ts) {
    u64 ticks = 0;
    for (u32 i = 0; i < g->nsub; i++) {
        const GpSub* s = &g->sub[i];
        u64 b = ts[s->q0], e = ts[s->q1];
        if (!s->q1 || gp_ticks(b, e) <= 0) continue;
        if (g_stats_busy.ended) {
            if (gp_ticks(g_stats_busy.end, e) <= 0) continue; /* within what is counted */
            if (gp_ticks(g_stats_busy.end, b) < 0) b = g_stats_busy.end;
        }
        ticks += (u64)gp_ticks(b, e);
        g_stats_busy.end = e;
        g_stats_busy.ended = 1;
    }
    u64 ns = (u64)((double)ticks * g_vk.props.limits.timestampPeriod);
    __atomic_add_fetch(&g_stats_busy.ns, ns, __ATOMIC_RELAXED);
    return ns;
}
/* the slot's work is done (frame_recycle, before the slot records again): its times into the sums */
typedef struct {
    u32 index, draws, w, h, fmt, aw, ah;
    u64 gva, vs, fs, ns;
} GpHeavy;
static GpHeavy g_heavy[48];
static u32 g_heavy_n;
void vk_gpuprof_frame_done(u32 slot) {
    GpSlot* g = g_slot[slot];
    int profile;
    /* a use not timed, or not read, comes between: the next spans don't continue from the last end */
    if (!g || !g->reset) {
        g_stats_busy.ended = 0;
        return;
    }
    /* its reset goes in again at the next use timed even when timing went off in this one: that use's timestamps
       would otherwise follow this one's in the pool, and be read with them */
    g->reset = 0;
    profile = gp_on();
    static u64 ts[GP_QUERIES];
    static u64 results[GP_QUERIES][2];
    if (!g->used || !gp_timed()) return;
    /* Some recorded timestamp slots can remain unavailable. NOT_READY for one such slot does not
       invalidate the completed submissions and passes. Read availability without waiting, require every referenced
       submission/pass timestamp, and omit only incomplete operation samples. Never use an unavailable value. */
    VkResult result = vkGetQueryPoolResults(g_vk.dev, g->pool, 0, g->used, sizeof results, results, sizeof results[0],
                                           VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    if (result != VK_SUCCESS && result != VK_NOT_READY) {
        g_stats_busy.ended = 0;
        return;
    }
    for (u32 i = 0; i < g->nsub; i++) {
        const GpSub* s = &g->sub[i];
        if (!s->q1 || !results[s->q0][1] || !results[s->q1][1]) {
            g_stats_busy.ended = 0;
            return;
        }
    }
    for (u32 i = 0; i < g->npass; i++) {
        u32 qi = g->pass[i].qi;
        if (!results[qi][1] || !results[qi + 1][1]) {
            g_stats_busy.ended = 0;
            return;
        }
    }
    u32 ndisp = 0;
    for (u32 i = 0; i < g->ndisp; i++) {
        u32 qi = g->disp[i].qi;
        if (results[qi][1] && results[qi + 1][1])
            g->disp[ndisp++] = g->disp[i];
        else
            g_lost++;
    }
    if (ndisp != g->ndisp)
        LOG_LIMIT(1, "vulkan: GPU timestamp readback omitted %u incomplete operation samples; submission and pass timestamps are complete\n",
                  g->ndisp - ndisp);
    g->ndisp = ndisp;
    for (u32 i = 0; i < g->used; i++) ts[i] = results[i][1] ? results[i][0] : 0;
    inkypaint_graphics_gpu_time(gp_busy(g, ts));
    if (!profile) return;
#if defined(SNX_TRACY)
    /* the frame's timestamps onto the GPU track. The context is announced calibrated when the device can put its
       clock next to the client's (a fresh pair of the two every frame, vk_gpuprof_clock), with the anchor then
       that very pair; else the GPU clock is anchored at this moment: the last timestamp was written before
       timeline_wait returned, so this is its CPU time. */
    if (snx_tracy_attached()) {
        int cal = vk_gpuprof_calibrated();
        i64 cpu = 0, gpu = 0;
        int have = cal && vk_gpuprof_clock(&cpu, &gpu);
        snx_tracy_gpu_cal_reconnect(&g_cal);
        /* A context is announced calibrated only with a pair in hand: without one the server has no anchor and
           applies no calibration to the times sent after it, which shows as times far from the CPU's. The flag
           latches at the announcement, so a context announced without one is never sent calibration events:
           the server would assert on a context it was told is uncalibrated. */
        if (snx_tracy_gpu_context(VK_GPU_CTX_GRAPHICS, have ? gpu : (i64)ts[g->used - 1],
                                  g_vk.props.limits.timestampPeriod, have, "graphics")) {
            snx_tracy_gpu_cal_announce(&g_cal, have, have ? cpu : 0); /* the anchor is the announcement's pair */
        }
        if (have) {
            i64 delta = snx_tracy_gpu_cal_delta(&g_cal, cpu);
            if (delta > 0) snx_tracy_gpu_calibrate(gpu, delta, VK_GPU_CTX_GRAPHICS);
        } else
            snx_tracy_gpu_sync((i64)ts[g->used - 1], VK_GPU_CTX_GRAPHICS);
        for (u32 i = 0; i < g->npass; i++) {
            const GpPass* p = &g->pass[i];
            if (!p->q0 || !p->q1) continue;
            snx_tracy_gpu_time((i64)ts[p->qi], p->q0, VK_GPU_CTX_GRAPHICS, p->ep);
            snx_tracy_gpu_time((i64)ts[p->qi + 1], p->q1, VK_GPU_CTX_GRAPHICS, p->ep);
        }
    }
#endif
    double period = g_vk.props.limits.timestampPeriod;
    for (u32 i = 0; i < g->ndisp; i++) {
        u64 ns = (u64)((double)(ts[g->disp[i].qi + 1] - ts[g->disp[i].qi]) * period);
        GpDKey* k = gp_dkey(g->disp[i].kind, g->disp[i].key);
        g_disp_ns += ns;
        g_disps++;
        if (!k) continue;
        k->ns += ns;
        k->n++;
        k->bytes += g->disp[i].bytes;
    }
    g->ndisp = 0;
    for (u32 i = 0; i < g->npass; i++) {
        const GpPass* p = &g->pass[i];
        u64 ns = (u64)((double)(ts[p->qi + 1] - ts[p->qi]) * period);
        GpKey* k = gp_key(p);
        g_pass_ns += ns;
        if (!k) continue;
        k->ns += ns;
        k->passes++;
        k->draws += p->draws;
        if (p->aw && p->ah) {
            if (p->aw > k->aw) k->aw = p->aw;
            if (p->ah > k->ah) k->ah = p->ah;
        } else
            k->area_unknown++;
        if (p->draws == 1 && (p->vs || p->fs)) {
            u64 h = (p->vs * 0x9E3779B97F4A7C15ull) ^ p->fs;
            for (u32 j = 0; j < GP_PROGS; j++) {
                GpProg* q = &g_prog[(h + j) & (GP_PROGS - 1)];
                if (!q->draws) {
                    q->vs = p->vs, q->fs = p->fs, q->w = p->w, q->h = p->h;
                }
                if (q->vs == p->vs && q->fs == p->fs) {
                    q->ns += ns;
                    q->draws++;
                    q->verts += (u64)p->count * (p->instances ? p->instances : 1);
                    if (p->w * p->h > q->w * q->h) q->w = p->w, q->h = p->h;
                    break;
                }
            }
        }
    }
    { /* the slot's heavy passes, in order, for the report (the last slot's) */
        g_heavy_n = 0;
        for (u32 i = 0; i < g->npass && g_heavy_n < 48; i++) {
            const GpPass* p = &g->pass[i];
            u64 ns = (u64)((double)(ts[p->qi + 1] - ts[p->qi]) * period);
            if (ns < 200000) continue;
            g_heavy[g_heavy_n++] = (GpHeavy){i, p->draws, p->w, p->h, p->fmt, p->aw, p->ah, p->gva, p->vs, p->fs, ns};
        }
    }
    gp_idle(g, ts, period);
    for (u32 i = 1; i < g->npass; i++) {
        const GpPass* p = &g->pass[i];
        int c = p->dispatches ? 0 : p->xfers ? 1 : p->barriers ? 2 : 3;
        u64 gns = (u64)((double)(ts[p->qi] - ts[g->pass[i - 1].qi + 1]) * period);
        g_gap_ns[c] += gns;
        g_gaps[c]++;
        if (c == 1) {
            int m = p->kind[2] ? 2 : p->kind[1] ? 1 : 0;
            g_mix_ns[m] += gns;
            g_mixes[m]++;
            g_mix_bytes[m] += p->bytes;
            g_mix_n[m] += p->kind[0] + p->kind[1] + p->kind[2];
        }
    }
    g_span_ns += (u64)((double)(ts[g->used - 1] - ts[0]) * period);
    g_frames++;
    static u64 last;
    u64 now = plat_ns();
    if (!last) last = now;
    if (now - last >= 10000000000ull) {
        last = now;
        gp_report();
    }
}
#if defined(SNX_TRACY)
/* a fresh pair of the GPU's clock and the client's, one driver call: CLOCK_MONOTONIC_RAW is the clock the Tracy
   client keeps its own time in, so the deltas between the pairs map the device's timestamps onto it. 0 without
   the extension or when the driver refused. */
int vk_gpuprof_clock(i64* cpu, i64* gpu) {
    static const VkCalibratedTimestampInfoEXT spec[2] = {
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, NULL, VK_TIME_DOMAIN_DEVICE_EXT},
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, NULL, VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_EXT}};
    u64 ts2[2], deviation;
    if (!vk_gpuprof_calibrated()) return 0;
    if (!VK_OK(vkGetCalibratedTimestampsEXT(g_vk.dev, 2, spec, ts2, &deviation))) return 0;
    *cpu = (i64)ts2[1];
    *gpu = (i64)ts2[0];
    return 1;
}
#endif
/* the graphics queue's busy and idle time over the report's window, a frame (present) at a time, and the CPU's waits
   for the GPU by kind (cmd.c) */
static void gp_idle_report(void) {
    static const char* const why[VK_SUB_N] = {"other",    "present",   "finish", "1 ms",
                                              "readback", "frame end", "split",  "background"};
    static const char* const wait[VK_WAIT_N] = {"finish", "frame slot reuse", "a release or result's submit"};
    static u64 wait0[VK_WAIT_N], waits0[VK_WAIT_N], cs0;
    u64 now = plat_ns(), presents = (u32)(g_vk_present - g_present0), wall = now - g_t0;
    double f = presents ? (double)presents : 1.0;
    char line[512];
    int at = 0;
    if (g_t0 && presents && g_subs) {
        u64 idle = 0;
        for (int c = 0; c < IDLE_N; c++) idle += g_idle_ns[c];
        LOG("vulkan: GPU queue over %llu presents (%.2f ms each): busy %.2f ms a present (%.0f%%), idle %.2f ms "
            "between submissions, %.1f submissions a present\n",
            (unsigned long long)presents, (double)wall / 1e6 / f, (double)g_busy_ns / 1e6 / f,
            100.0 * (double)g_busy_ns / (double)wall, (double)idle / 1e6 / f, (double)g_subs / f);
        for (int c = 0; c < IDLE_N; c++)
            if (g_idles[c])
                LOG("vulkan: GPU   idle, %s: %.2f ms a present, %.1f times\n", g_idle_name[c],
                    (double)g_idle_ns[c] / 1e6 / f, (double)g_idles[c] / f);
        for (int k = 0; k < VK_WAIT_N; k++)
            at += snprintf(line + at, sizeof line - (size_t)at, "%s %s %.2f ms (%.1f, idle after them %.2f ms)",
                           k ? "," : "", wait[k], (double)(g_vk_wait_ns[k] - wait0[k]) / 1e6 / f,
                           (double)(g_vk_waits[k] - waits0[k]) / f, (double)g_round_ns[k] / 1e6 / f);
        LOG("vulkan: GPU   the GPU thread's waits for the graphics queue a present:%s; for the compute queue %.2f ms\n",
            line, (double)(__atomic_load_n(&g_vk_cs_wait_ns, __ATOMIC_RELAXED) - cs0) / 1e6 / f);
        at = 0;
        for (int w = 0; w < VK_SUB_N; w++)
            at += snprintf(line + at, sizeof line - (size_t)at, "%s %s %.1f", w ? "," : "", why[w],
                           (double)g_sub_why[w] / f);
        LOG("vulkan: GPU   submissions a present by why:%s\n", line);
        for (int c = 0; c < HOLD_N; c++)
            if (g_holds[c])
                LOG("vulkan: GPU   busy in submissions holding %s: %.2f ms a present, %.1f of them\n", g_hold_name[c],
                    (double)g_hold_ns[c] / 1e6 / f, (double)g_holds[c] / f);
    }
    memset(g_hold_ns, 0, sizeof g_hold_ns);
    memset(g_holds, 0, sizeof g_holds);
    for (int k = 0; k < VK_WAIT_N; k++) {
        wait0[k] = g_vk_wait_ns[k];
        waits0[k] = g_vk_waits[k];
    }
    cs0 = __atomic_load_n(&g_vk_cs_wait_ns, __ATOMIC_RELAXED);
    memset(g_idle_ns, 0, sizeof g_idle_ns);
    memset(g_idles, 0, sizeof g_idles);
    memset(g_round_ns, 0, sizeof g_round_ns);
    memset(g_sub_why, 0, sizeof g_sub_why);
    g_busy_ns = g_subs = 0;
    g_t0 = now;
    g_present0 = g_vk_present;
}
static int dkey_cmp(const void* a, const void* b) {
    u64 x = ((const GpDKey*)a)->ns, y = ((const GpDKey*)b)->ns;
    return x < y ? 1 : x > y ? -1 : 0;
}
static int prog_cmp(const void* a, const void* b) {
    u64 x = ((const GpProg*)a)->ns, y = ((const GpProg*)b)->ns;
    return x < y ? 1 : x > y ? -1 : 0;
}
static int key_cmp(const void* a, const void* b) {
    u64 x = ((const GpKey*)a)->ns, y = ((const GpKey*)b)->ns;
    return x < y ? 1 : x > y ? -1 : 0;
}
/* the window's gaps and idle time as plots: the log's sums, so a --tracy run whose setting is off still shows where
   the GPU's time went. The gaps are per frame, the idle time per present, and the busy share of the window's wall */
static void gp_plots(void) {
    u64 now = plat_ns(), presents = (u32)(g_vk_present - g_present0), wall = now - g_t0;
    double f = g_frames ? (double)g_frames : 1.0;
    for (int c = 0; c < 4; c++) SNX_PLOT(g_gap_plot[c], (double)g_gap_ns[c] / 1e6 / f);
    for (int c = 0; c < IDLE_N; c++)
        SNX_PLOT(g_idle_plot[c], presents ? (double)g_idle_ns[c] / 1e6 / (double)presents : 0.0);
    if (g_t0 && wall) SNX_PLOT("gpu busy", 100.0 * (double)g_busy_ns / (double)wall);
    SNX_PLOT("gpu submissions/frame", (double)g_subs / f);
}
/* the targets that took the most GPU time, then a fresh sum */
static void gp_report(void) {
    for (u32 i = 0; i < g_heavy_n; i++) {
        const GpHeavy* h = &g_heavy[i];
        LOG("vulkan: GPU   pass %u: %.3f ms, %u draws, target %llx %ux%u (drawn %ux%u) format %u, first vs %016llx fs "
            "%016llx\n",
            h->index, h->ns / 1e6, h->draws, (unsigned long long)h->gva, h->w, h->h, h->aw, h->ah, h->fmt,
            (unsigned long long)h->vs, (unsigned long long)h->fs);
    }
    if (!g_frames) return;
    gp_plots();
    if (g_on <= 0) {
        /* the setting is off and the client asked for the sums: the plots have them, and the next window starts */
        memset(g_mix_ns, 0, sizeof g_mix_ns);
        memset(g_mixes, 0, sizeof g_mixes);
        memset(g_mix_bytes, 0, sizeof g_mix_bytes);
        memset(g_mix_n, 0, sizeof g_mix_n);
        memset(g_gap_ns, 0, sizeof g_gap_ns);
        memset(g_gaps, 0, sizeof g_gaps);
        memset(g_key, 0, sizeof g_key);
        g_pass_ns = g_span_ns = g_frames = g_lost = 0;
        gp_idle_report();
        return;
    }
    static GpKey sorted[GP_KEYS];
    memcpy(sorted, g_key, sizeof sorted);
    qsort(sorted, GP_KEYS, sizeof *sorted, key_cmp);
    LOG("vulkan: GPU over %llu frames: %.2f ms a frame in passes, %.2f ms from the first pass to the last, %llu passes "
        "untimed\n",
        (unsigned long long)g_frames, (double)g_pass_ns / 1e6 / (double)g_frames,
        (double)g_span_ns / 1e6 / (double)g_frames, (unsigned long long)g_lost);
    for (int c = 0; c < 4; c++)
        if (g_gaps[c])
            LOG("vulkan: GPU   gaps %s: %.2f ms a frame, %llu of them\n", g_gap_name[c],
                (double)g_gap_ns[c] / 1e6 / (double)g_frames, (unsigned long long)g_gaps[c]);
    for (int m = 0; m < 3; m++)
        if (g_mixes[m])
            LOG("vulkan: GPU     copy gaps %s: %.2f ms a frame, %llu gaps, %llu copies, %.2f MB of buffer copies a frame\n",
                g_mix_name[m], (double)g_mix_ns[m] / 1e6 / (double)g_frames, (unsigned long long)g_mixes[m],
                (unsigned long long)g_mix_n[m], (double)g_mix_bytes[m] / 1048576.0 / (double)g_frames);
    memset(g_mix_ns, 0, sizeof g_mix_ns);
    memset(g_mixes, 0, sizeof g_mixes);
    memset(g_mix_bytes, 0, sizeof g_mix_bytes);
    memset(g_mix_n, 0, sizeof g_mix_n);
    memset(g_gap_ns, 0, sizeof g_gap_ns);
    memset(g_gaps, 0, sizeof g_gaps);
    for (int i = 0; i < 12 && sorted[i].passes; i++)
        LOG("vulkan: GPU   %.2f ms a frame: %llu passes, %llu draws, target %llx %ux%u format %u "
            "(scissor bounds up to %ux%u, %llu passes with unknown bounds)\n",
            (double)sorted[i].ns / 1e6 / (double)g_frames, (unsigned long long)sorted[i].passes,
            (unsigned long long)sorted[i].draws, (unsigned long long)sorted[i].gva, sorted[i].w, sorted[i].h,
            sorted[i].fmt, sorted[i].aw, sorted[i].ah, (unsigned long long)sorted[i].area_unknown);
    memset(g_key, 0, sizeof g_key);
    /* the dispatches by tag: compute programs by key (vulkan: compute KEY ready), and the renderer's own pipelines by
       their VK_PROF_* */
    if (g_disps) {
        static const char* const own[VK_PROF_N] = {[VK_PROF_NONE] = "untagged",
                                                   [VK_PROF_ASTC] = "the ASTC decode",
                                                   [VK_PROF_BC7] = "the BC7 encode",
                                                   [VK_PROF_BC7_BACKGROUND] = "the background's ASTC decode and BC7 "
                                                                              "encode",
                                                   [VK_PROF_MIRROR_FOLD] = "the GPU mirror's fold",
                                                   [VK_PROF_MIRROR_HARVEST] = "the GPU mirror's harvest",
                                                   [VK_PROF_WLOG_MERGE] = "the write log's merge",
                                                   [VK_PROF_BL_MOVE] = "a block linear move",
                                                   [VK_PROF_DEPTH_PACK] = "the depth pack",
                                                   [VK_PROF_TEXCONV] = "a texture conversion",
                                                   [VK_PROF_VIC] = "a VIC composition",
                                                   [VK_PROF_XFB_INDIRECT] = "transform feedback's draw arguments",
                                                   [VK_PROF_QUERY_PREDICATE] = "the queries' predicates",
                                                   [VK_PROF_QUERY_COMPARE] = "a query compare",
                                                   [VK_PROF_QUERY_COUNT] = "the queries' counts"};
        static GpDKey ds[GP_DKEYS];
        memcpy(ds, g_dkey, sizeof ds);
        qsort(ds, GP_DKEYS, sizeof *ds, dkey_cmp);
        static const char* const kinds[VK_OP_N] = {"dispatch", "buffer copy", "buffer to image copy",
                                                   "image to buffer copy", "image copy"};
        LOG("vulkan: GPU   dispatches and copies: %.2f ms a frame, %llu of them timed\n",
            (double)g_disp_ns / 1e6 / (double)g_frames, (unsigned long long)g_disps);
        for (int i = 0; i < 16 && ds[i].n; i++) {
            char what[96];
            if (ds[i].kind != VK_OP_DISPATCH) /* a copy: by where it was recorded, from vk_gpuprof_base */
                snprintf(what, sizeof what, "recorded at base%+lld", (long long)ds[i].key);
            else if (ds[i].key < VK_PROF_N)
                snprintf(what, sizeof what, "the renderer's own, %s", own[ds[i].key]);
            else
                snprintf(what, sizeof what, "compute %016llx", (unsigned long long)ds[i].key);
            LOG("vulkan: GPU     %.2f ms a frame (%.3f ms each, %.1f MB a frame): %llu %s, %s\n",
                (double)ds[i].ns / 1e6 / (double)g_frames, (double)ds[i].ns / 1e6 / (double)ds[i].n,
                (double)ds[i].bytes / 1048576.0 / (double)g_frames, (unsigned long long)ds[i].n, kinds[ds[i].kind],
                what);
        }
        memset(g_dkey, 0, sizeof g_dkey);
        g_disp_ns = g_disps = 0;
    }
    if (g_settings.gpu_profile == 2) {
        static GpProg ps[GP_PROGS];
        memcpy(ps, g_prog, sizeof ps);
        qsort(ps, GP_PROGS, sizeof *ps, prog_cmp);
        for (int i = 0; i < 30 && ps[i].draws; i++)
            LOG("vulkan: GPU   draw %.3f ms a frame: %llu draws (%.1f a frame, %.3f ms each), %llu vertices, vs %016llx fs "
                "%016llx, target up to %ux%u\n",
                (double)ps[i].ns / 1e6 / (double)g_frames, (unsigned long long)ps[i].draws,
                (double)ps[i].draws / (double)g_frames, (double)ps[i].ns / 1e6 / (double)ps[i].draws,
                (unsigned long long)ps[i].verts, (unsigned long long)ps[i].vs, (unsigned long long)ps[i].fs, ps[i].w,
                ps[i].h);
        memset(g_prog, 0, sizeof g_prog);
    }
    g_pass_ns = g_span_ns = g_frames = g_lost = 0;
    gp_idle_report();
}
