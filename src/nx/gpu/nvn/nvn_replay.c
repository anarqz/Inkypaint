/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* nvn's replay: a queue's submitted recordings run on the GPU thread, in submission order, as a GPFIFO
   submission's methods do (neutral_draw_state's 4f: never at record time, since a recording may be submitted many
   times and what it reads changes between). Each queue keeps the state its commands set (gpu/nvn/nvn_draw.c), which
   makes the renderer's draw state of it as maxwell/draw_state.c makes a channel's, for the draws and clears.

   What the CPU sees happens in order too: counter reports and event writes through the renderer's ordered releases,
   fences as increments of the queue's syncpoint. A sync is fenced at submission with the syncpoint value its point
   will reach, and signals when the GPU thread has replayed up to it and the renderer's work before it is done (the
   stream increment gpu.c makes after a GPFIFO job's work). A window present shows the presented texture once the
   work before it is replayed, and its point on the presents' own syncpoint is reached once the display shows it (the
   renderer learns when, renderer.h present_buffer's shown_syncpt) */
#include "nx/gpu/nvn/nvn_replay.h"
#include "nx/gpu/nvn/nvn_state.h"
#include "nx/gpu/nvn/nvn_copy.h"
#include "nx/gpu/nvn/nvn_draw.h"
#include "nx/gpu/gpu.h"
#include "nx/gpu/nvn/nvn_object.h"
#include "nx/hle/pool.h"
#include "nx/runtime/options.h"
#include "nx/gpu/renderer.h"
#include "nx/hle/services/nvdrv.h"
#include "nx/runtime/clock.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include <string.h>

/* What the CPU sees of a submission: a fence's syncpoint increment, or bytes the stream writes (counter reports, event
   writes, an event's add of v to what is there) */
enum { FX_FENCE, FX_WRITE, FX_ADD };

enum { JOB_SUBMIT, JOB_FENCE, JOB_PRESENT, JOB_DESTROY };

u32 nvn_replay_queue(void) {
    u32 i;
    pm_lock(&g_nvn.replay.lock);
    for (i = 0; i < NVN_QUEUES && g_nvn.replay.q[i].syncpt; i++) {}
    if (i == NVN_QUEUES) fatal("nvn: more than %d live queues", NVN_QUEUES);
    if (!g_nvn.replay.shown) g_nvn.replay.shown = syncpt_alloc();
    nvn_draw_init(&g_nvn.replay.q[i].d, 0x80000000u | i); /* renderer.h: the NVN replay's queues from 0x80000000 */
    g_nvn.replay.q[i].syncpt = syncpt_alloc();
    g_nvn.replay.q[i].issued = syncpt_read(g_nvn.replay.q[i].syncpt);
    pm_unlock(&g_nvn.replay.lock);
    return i + 1;
}
u32 nvn_replay_syncpt(u32 queue) { return queue ? g_nvn.replay.q[queue - 1].syncpt : 0; }
u32 nvn_replay_shown_syncpt(void) { return g_nvn.replay.shown; }

/* ---- the records */
typedef void (*RecordFn)(void* ctx, u32 op, u64 payload, u32 size);
/* each record of the recording at p, in order: a JUMP continues in another segment, a CALL runs another recording,
   the recording's last record (or the empty recording's END) returns */
static void walk(u64 p, RecordFn fn, void* ctx, int depth) {
    if (depth > 8) fatal("nvn: recordings call each other more than 8 deep (at %llx)", (unsigned long long)p);
    u32 prev = OP_BEGIN;
    u64 start = p, piece = p; /* piece: where the records walked now start, its handle or the last JUMP's target */
    for (;;) {
        NvnRecHdr h;
        u32 op;
        memcpy(&h, GP(p), sizeof h);
        __atomic_thread_fence(__ATOMIC_ACQUIRE); /* a JUMP's target is written before its header (nvn_cmd.c) */
        op = NVN_REC_OP(h.op);
        if (op >= OP_COUNT_ || h.size < 8 || (h.size & 7)) {
            char where[512];
            nvn_cmd_describe(piece, where, sizeof where);
            fatal("nvn: a command record at %llx (after a record of op %u) has op %u and size %u, which nvn "
                  "never writes%s",
                  (unsigned long long)p, prev, op, h.size, where);
        }
        prev = op;
        if (op == OP_END) return;
        if (op == OP_JUMP || op == OP_CALL) {
            u64 to = gr64(p + 8);
            /* A game may record over a recording while another of its threads still submits it: the console's GPU
               then runs the commands both left there. Past a jump into a piece still cut from, or to where no record
               can start (a record the new one is writing now), nothing is final */
            if (!to || (to & 7) || (op == OP_JUMP && nvn_cmd_unfinished(to))) {
                LOG_LIMIT(4,
                          "nvn: the submitted recording %llx goes on in records its command buffer is writing now "
                          "(%s to %llx): the game records over a recording it submits, which ends there\n",
                          (unsigned long long)start, op == OP_JUMP ? "a jump" : "a call", (unsigned long long)to);
                return;
            }
            if (op == OP_JUMP) {
                p = piece = to;
                continue;
            }
            walk(to, fn, ctx, depth + 1);
        } else
            fn(ctx, op, p + 8, h.size - 8);
        if (h.op & NVN_REC_LAST) return;
        p += h.size;
    }
}

void nvn_sync_hold(u64* ready, u32* shown, const NvnSync* s) {
    if (!__atomic_load_n(&s->fenced, __ATOMIC_ACQUIRE)) return;
    if (s->ready > *ready) *ready = s->ready;
    if (!*shown || (s->shown && (i32)(s->shown - *shown) > 0)) *shown = s->shown;
}

/* The slot of the event at GPU address gva among those the GPU signals, made under g_nvn.replay.lock when make is set:
   NULL when it has none (or no room is left, which is said once) */
static NvnGpuEvent* gpu_event(u64 gva, int make) {
    u32 i, h = (u32)((gva >> 2) * 0x9E3779B97F4A7C15ull >> 56) % NVN_GPU_EVENTS;
    for (i = 0; i < NVN_GPU_EVENTS; i++) {
        NvnGpuEvent* e = &g_nvn.replay.gpu_events[(h + i) % NVN_GPU_EVENTS];
        u64 at = __atomic_load_n(&e->gva, __ATOMIC_ACQUIRE);
        if (at == gva) return e;
        if (at) continue;
        if (!make) return NULL;
        __atomic_store_n(&e->gva, gva, __ATOMIC_RELEASE);
        return e;
    }
    if (make) LOG_LIMIT(1, "nvn: the GPU signals more than %d events, which nvn counts\n", NVN_GPU_EVENTS);
    return NULL;
}

/* at submission, in record order: each fence the recordings hold gets the syncpoint value its point reaches, and the
   work after a wait is held behind its sync (the GPU thread has nothing to wait for: what a sync fenced before the
   submission waits for is replayed before it, in order) */
typedef struct {
    u32 syncpt, shown;
    u64 ready;
} Promise;
static void promise(void* ctx, u32 op, u64 payload, u32 size) {
    Promise* pr = (Promise*)ctx;
    NvnSync* s;
    (void)size;
    if (op == OP_WAIT_SYNC) {
        s = NVN_OBJ(NvnSync, gr64(payload));
        if (!__atomic_load_n(&s->fenced, __ATOMIC_ACQUIRE))
            LOG_LIMIT(4, "nvn: a recording waits for sync %llx, which nothing fenced before its submission\n",
                      (unsigned long long)gr64(payload));
        nvn_sync_hold(&pr->ready, &pr->shown, s);
        return;
    }
    if (op == OP_SIGNAL_EVENT) { /* counted until the GPU thread reaches it (event_wait) */
        NvnGpuEvent* e = gpu_event(NVN_OBJ(const NvnPSignalEvent, payload)->value, 1);
        if (e) __atomic_add_fetch(&e->pending, 1, __ATOMIC_RELEASE);
        return;
    }
    if (op != OP_FENCE_SYNC) return;
    s = NVN_OBJ(NvnSync, gr64(payload));
    s->syncpt = pr->syncpt;
    s->value = syncpt_promise(pr->syncpt, 1);
    s->ready = pr->ready;
    s->shown = pr->shown;
    __atomic_store_n(&s->fenced, 1, __ATOMIC_RELEASE);
}

/* a syncpoint increment once the renderer's work before it is done (gpu.c's stream_incr) */
static void stream_incr(u32 id) {
    if (g_renderer->stream_incr)
        g_renderer->stream_incr(id);
    else
        syncpt_incr(id);
}

/* the queue's syncpoint up by one once the work replayed before it is done (GPU thread) */
static void queue_incr(NvnReplayQueue* q) {
    __atomic_add_fetch(&q->issued, 1, __ATOMIC_RELEASE);
    stream_incr(q->syncpt);
}

/* on the GPU thread: a record's work */
typedef struct {
    NvnReplayQueue* q;
    u64 submit_ticks; /* the guest's tick when the game submitted the recordings (NvnJob's) */
} Replay;

/* The timestamp a counter report carries, in the guest's ticks: with gpu_timestamps (maxwell/engines.c's gpu_ticks says
   why) the tick the game submitted its recordings at, as a GPU that kept up would stamp them, else the tick the GPU
   thread reached the report at. Stamped when reached, the time between a frame's first and last reports is how long
   this computer took to replay its commands, which a game that scales its resolution by its GPU time takes for an
   overloaded GPU. Each stamp is past the one before, as the GPU's own clock never stands still */
static u64 stamp(u64 submit_ticks) {
    u64 t = g_settings.gpu_timestamps && submit_ticks ? submit_ticks : guest_ticks();
    if (t <= g_nvn.replay.last_ticks) t = g_nvn.replay.last_ticks + 1;
    return g_nvn.replay.last_ticks = t;
}

/* A sync signals, an event is written, once the work before it is done, and the game may then take back the memory
   of the recordings it covers. The walk still reads records after them (at least the END), which on the console the
   GPU had fetched by then: what the CPU sees of a submission happens once all of it is read, in order, after its
   work, which is later than the console but never earlier */
static void effect(u32 kind, u64 gva, const void* data, u32 len) {
    NvnReplayState* st = &g_nvn.replay;
    if (st->nfx == NVN_EFFECTS)
        fatal("nvn: a submission signals more than %u fences and events, which nvn holds", NVN_EFFECTS);
    NvnEffect* e = &st->fx[st->nfx++];
    e->kind = kind;
    e->gva = gva;
    e->len = len;
    if (len) memcpy(e->data, data, len);
}
static void effects(NvnReplayQueue* q) {
    NvnReplayState* st = &g_nvn.replay;
    u32 i;
    for (i = 0; i < st->nfx; i++) {
        NvnEffect* e = &st->fx[i];
        if (e->kind == FX_FENCE) {
            queue_incr(q);
            continue;
        }
        if (e->kind == FX_ADD) { /* what is there as the stream sees it, past the releases queued before (gmem_read): an
                                    event's 32-bit value, which the game's CPU waits on */
            u32 v;
            memcpy(&v, e->data, 4);
            v += gmem_r32(e->gva);
            memcpy(e->data, &v, 4);
        }
        gpu_release_write(e->gva, e->data, e->len);
        { /* an event's signal, reached (event_wait) */
            NvnGpuEvent* g = gpu_event(e->gva, 0);
            if (g) __atomic_sub_fetch(&g->pending, 1, __ATOMIC_RELEASE);
        }
    }
    st->nfx = 0;
}
/* An event the work after it waits for, as the console's GPU waits for it (nvnCommandBufferWaitEvent): until its
   value equals v, or for GEQUAL_WRAP is v or past it. One game records such a wait in its render queue's frame, which
   its main thread then lets go from the CPU (nvnEventSignal) once it has written the frame's camera: replayed at once,
   the frame was drawn with the camera of the frame before now and then, a black flash where the camera moved. What
   the stream wrote is read past its releases queued before (gmem_r32).

   The GPU thread replays every queue's work in turn, where the console's GPU runs another queue's while one waits. So
   the wait is only for what can come while the GPU thread stands here: the CPU's write, with no GPU signal of the
   event submitted and not yet reached (that game's queues signal each other's events too), and no guest thread waiting
   for work the GPU thread hasn't reached (nvn_replay_block: that game's main thread waits for the frame before's fence,
   which the render thread at times submits after this). Its main thread lets the frame go only after a load at times,
   over 100 ms later: EVENT_WAIT_NS only keeps a dependency nvn doesn't see from holding the GPU thread for good */
#define EVENT_WAIT_NS 2000000000ll
void nvn_replay_event_signaled(void) {
    __atomic_add_fetch(&g_nvn.replay.events, 1, __ATOMIC_RELEASE);
    plat_wake_word(&g_nvn.replay.events);
}
u32 nvn_replay_block(u32 id, u32 value) {
    u64 w = (u64)id << 32 | value, none = 0;
    u32 i;
    for (i = 0; i < NVN_BLOCKED; i++)
        if (__atomic_compare_exchange_n(&g_nvn.replay.blocked[i], &none, w, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            nvn_replay_event_signaled(); /* the GPU thread looks again */
            return i;
        } else
            none = 0;
    return NVN_BLOCKED;
}
void nvn_replay_unblock(u32 slot) {
    if (slot < NVN_BLOCKED) __atomic_store_n(&g_nvn.replay.blocked[slot], 0, __ATOMIC_RELEASE);
}
/* whether a guest thread waits for work of a queue's that the GPU thread hasn't replayed yet */
static int blocked_behind(void) {
    u32 i, k;
    for (i = 0; i < NVN_BLOCKED; i++) {
        u64 w = __atomic_load_n(&g_nvn.replay.blocked[i], __ATOMIC_ACQUIRE);
        if (!w) continue;
        for (k = 0; k < NVN_QUEUES; k++)
            if (g_nvn.replay.q[k].syncpt == (u32)(w >> 32) &&
                (i32)((u32)w - __atomic_load_n(&g_nvn.replay.q[k].issued, __ATOMIC_ACQUIRE)) > 0)
                return 1;
    }
    return 0;
}
static int event_met(const NvnPSignalEvent* e) {
    u32 v = gmem_r32(e->value);
    return e->mode == NVN_EVENT_WAIT_MODE_GEQUAL_WRAP ? (i32)(v - e->v) >= 0 : v == e->v;
}
static void event_wait(const NvnPSignalEvent* e) {
    u64 start = plat_ns(), now;
    for (;;) {
        u32 seen = __atomic_load_n(&g_nvn.replay.events, __ATOMIC_ACQUIRE);
        const NvnGpuEvent* g = gpu_event(e->value, 0);
        if (event_met(e) || (g && __atomic_load_n(&g->pending, __ATOMIC_ACQUIRE)) || blocked_behind()) return;
        now = plat_ns();
        if (now - start >= (u64)EVENT_WAIT_NS) {
            LOG_LIMIT(8, "nvn: the GPU waited %lld ms for event %llx to reach %u (mode %u), which it holds at %u: "
                         "the work after it goes on\n",
                      EVENT_WAIT_NS / 1000000, (unsigned long long)e->value, e->v, e->mode, gmem_r32(e->value));
            return;
        }
        plat_wait_word(&g_nvn.replay.events, seen, EVENT_WAIT_NS - (i64)(now - start));
    }
}
static void replay(void* ctx, u32 op, u64 payload, u32 size) {
    NvnReplayQueue* q = ((Replay*)ctx)->q;
    /* the CPU's texel reads and writes take effect when the CPU makes them, not after the submission: a read waited
       for the whole replay (3 ms a submission, 1.7 ms a read) */
    nvn_copy_early();
    switch (op) {
        case OP_FENCE_SYNC: effect(FX_FENCE, 0, NULL, 0); break;
        case OP_WAIT_SYNC: break; /* held at submission (promise) */
        case OP_WAIT_EVENT: event_wait(NVN_OBJ(const NvnPSignalEvent, payload)); break;
        case OP_REPORT_COUNTER: {
            /* {counter, timestamp}, written in order with the stream, as the 3D engine's reports are (a render enable
               later in the same submission reads it, maxwell/engines.c): samples passed as the renderer counts the
               queue's draws since its reset, else a made-up count, so an occlusion test before any reset finds
               something drawn; the timestamp types put 0 in the counter, as the game's driver writes them (a report
               of payload 0). One game makes each conditional clear of a target run once a frame that way: it sets the
               counter to 1, clears when it differs from the word 16 bytes on, and then reports a timestamp over it */
            const NvnPReportCounter* r = NVN_OBJ(const NvnPReportCounter, payload);
            u8 v[16];
            u64 ticks = stamp(((Replay*)ctx)->submit_ticks);
            if (r->type == NVN_COUNTER_TYPE_SAMPLES_PASSED && nvn_draw_samples(&q->d, r->address, ticks)) break;
            snx_st_le64(v, r->type == NVN_COUNTER_TYPE_SAMPLES_PASSED ? 1000 : 0);
            snx_st_le64(v + 8, ticks);
            gpu_release_write(r->address, v, sizeof v);
            break;
        }
        case OP_SIGNAL_EVENT: {
            const NvnPSignalEvent* e = NVN_OBJ(const NvnPSignalEvent, payload);
            effect(e->mode == NVN_EVENT_SIGNAL_MODE_ADD ? FX_ADD : FX_WRITE, e->value, &e->v, sizeof e->v);
            break;
        }
        default:
            if (!nvn_draw_record(&q->d, op, payload, size) && !nvn_copy_record(op, payload, size, q->stride) &&
                !(g_nvn.replay.unknown >> op & 1)) {
                g_nvn.replay.unknown |= 1ull << op; /* each once */
                LOG("nvn: records of op %u aren't replayed yet\n", op);
            }
            break;
    }
}

static void run(void* arg) {
    NvnJob* j = (NvnJob*)arg;
    NvnReplayQueue* q = &g_nvn.replay.q[j->queue - 1];
    switch (j->kind) {
        case JOB_SUBMIT: {
            Replay r;
            u32 i;
            r.q = q;
            r.submit_ticks = j->submit_ticks;
            if (g_renderer->stream_run) g_renderer->stream_run(1);
            for (i = 0; i < j->n; i++) walk(j->handles[i], replay, &r, 0);
            effects(q);
            if (g_renderer->stream_run) g_renderer->stream_run(0);
            __atomic_add_fetch(&g_nvn.replay.walked, 1, __ATOMIC_RELEASE); /* its records are read */
            break;
        }
        case JOB_FENCE: queue_incr(q); break;
        case JOB_DESTROY:
            nvn_draw_free(&q->d);
            queue_incr(q);
            break;
        case JOB_PRESENT: {
            const NvnReplayPresent* p = &j->present;
            u64 cpu = p->gva ? gmmu_translate(p->gva) : 0;
            if (g_renderer_up && cpu)
                g_renderer->present_buffer(cpu, p->w, p->h, p->pitch, p->linear ? 0 : 3, p->bhl, p->fmt, p->crop,
                                           p->transform, p->released_ns, p->period_ns, g_nvn.replay.shown);
            else if (g_renderer_up) /* nothing to show: black, which still ends the renderer's frame */
                g_renderer->present_buffer(0, 0, 0, 0, 0, 0, 0, p->crop, 0, p->released_ns, p->period_ns,
                                           g_nvn.replay.shown);
            else /* no display to reach */
                syncpt_incr(g_nvn.replay.shown);
            queue_incr(q); /* shown: the window's texture comes free (nvn_WindowAcquireTexture) */
            break;
        }
    }
    /* the stream stops here, as gpu.c's job_end: the renderer holds a stream's releases (its increments and writes)
       until then (release.c), and the game may now look at them */
    if (g_renderer->stream_end) g_renderer->stream_end();
    pm_lock(&g_nvn.replay.lock);
    POOL_PUT(j);
    pm_unlock(&g_nvn.replay.lock);
}

/* work for the GPU thread, from the pool (under g_nvn.replay.lock): non-zero before the lock is let go, as its queue
   is 1 up */
static NvnJob* job(u32 queue, u32 kind, u32 n) {
    if (n > NVN_JOB_HANDLES)
        fatal("nvn: a submission of %u command handles, more than the %u nvn holds", n, NVN_JOB_HANDLES);
    NvnJob* j = POOL_TAKE(g_nvn.replay.jobs, g_nvn.replay.next_job, "NVN jobs");
    if (!j)
        fatal("nvn: more than %u submissions, fences and presents queued for the GPU thread at once, which nvn "
              "holds",
              NVN_JOBS);
    j->queue = queue;
    j->kind = kind;
    j->n = n;
    return j;
}
void nvn_replay_submit(u32 queue, u32 n, u64 handles, u64* ready, u32* shown) {
    pm_lock(&g_nvn.replay.lock);
    NvnJob* j = job(queue, JOB_SUBMIT, n);
    pm_unlock(&g_nvn.replay.lock);
    Promise p;
    u32 i;
    p.syncpt = nvn_replay_syncpt(queue);
    p.shown = *shown;
    p.ready = *ready;
    j->submit_ticks = guest_ticks();
    for (i = 0; i < n; i++) j->handles[i] = gr64(handles + 8 * (u64)i);
    /* what the CPU wrote before the submission is for its work to see: the renderer's caches check guest memory
       again (gpu.c does the same before a GPFIFO job) */
    if (g_renderer->mem_may_have_changed) g_renderer->mem_may_have_changed();
    pm_lock(&g_nvn.replay.lock);
    for (i = 0; i < n; i++) walk(j->handles[i], promise, &p, 0);
    __atomic_add_fetch(&g_nvn.replay.submitted, 1, __ATOMIC_RELEASE);
    gpu_call(run, j, NULL, 0);
    pm_unlock(&g_nvn.replay.lock);
    nvn_replay_event_signaled(); /* a wait for an event may now find a GPU signal of it submitted (event_wait) */
    *ready = p.ready;
    *shown = p.shown;
}
u64 nvn_replay_submitted(void) { return __atomic_load_n(&g_nvn.replay.submitted, __ATOMIC_ACQUIRE); }
u64 nvn_replay_walked(void) { return __atomic_load_n(&g_nvn.replay.walked, __ATOMIC_ACQUIRE); }
void nvn_replay_fence(u32 queue, u64 sync, u64 ready, u32 shown) {
    NvnSync* s = NVN_OBJ(NvnSync, sync);
    pm_lock(&g_nvn.replay.lock);
    s->syncpt = nvn_replay_syncpt(queue);
    s->value = syncpt_promise(s->syncpt, 1);
    s->ready = ready;
    s->shown = shown;
    __atomic_store_n(&s->fenced, 1, __ATOMIC_RELEASE);
    gpu_call(run, job(queue, JOB_FENCE, 0), NULL, 0);
    pm_unlock(&g_nvn.replay.lock);
}
void nvn_replay_queue_free(u32 queue) {
    u32 id = nvn_replay_syncpt(queue), value, slot;
    pm_lock(&g_nvn.replay.lock);
    value = syncpt_promise(id, 1);
    gpu_call(run, job(queue, JOB_DESTROY, 0), NULL, 0);
    pm_unlock(&g_nvn.replay.lock);
    slot = nvn_replay_block(id, value);
    syncpt_wait(id, value, -1);
    nvn_replay_unblock(slot);
    pm_lock(&g_nvn.replay.lock);
    syncpt_free(id);
    g_nvn.replay.q[queue - 1] = (NvnReplayQueue){0};
    pm_unlock(&g_nvn.replay.lock);
}
void nvn_replay_finish(u32 queue) {
    u32 id = nvn_replay_syncpt(queue), value, slot;
    pm_lock(&g_nvn.replay.lock);
    value = syncpt_promise(id, 1);
    gpu_call(run, job(queue, JOB_FENCE, 0), NULL, 0);
    pm_unlock(&g_nvn.replay.lock);
    slot = nvn_replay_block(id, value);
    syncpt_wait(id, value, -1);
    nvn_replay_unblock(slot);
}
u32 nvn_replay_present(u32 queue, const NvnReplayPresent* p, u32* shown) {
    u32 value;
    pm_lock(&g_nvn.replay.lock);
    NvnJob* j = job(queue, JOB_PRESENT, 0);
    j->present = *p;
    value = syncpt_promise(nvn_replay_syncpt(queue), 1);
    *shown = syncpt_promise(g_nvn.replay.shown, 1); /* the presents reach the display in the order queued here */
    gpu_call(run, j, NULL, 0);
    pm_unlock(&g_nvn.replay.lock);
    return value;
}
