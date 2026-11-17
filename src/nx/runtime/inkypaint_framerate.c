/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* Exact-build task scheduling and render-camera interpolation experiment. Off by default. */
#include "nx/runtime/inkypaint_framerate.h"
#include "nx/runtime/inkypaint_frame_clock.h"
#include "nx/runtime/inkypaint_frame_policy.h"
#include "nx/runtime/options.h"
#include "nx/runtime/inkypaint_camera_math.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/guest_jit.h"
#include "nx/runtime/loader.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include "nx/runtime/clock.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nx/hle/hle.h"
#include "nx/memory/mem.h"

#define BUILD_GRAPH 0xcad8520ull
#define MODULE_CALC 0xcda80d0ull
#define FRAME 0xc5316d4ull
#define CALC 0x925b1b0ull
/* sead::ControllerMgr::calc: refresh devices, then derive each controller's
   held/trigger/release state. Both stages must share the consumers' tick. */
#define INPUT_CALC 0xc5a2030ull
#define CAMERA_VIEW 0xc64c570ull
#define SCENE_CAMERA_VIEW 0xc65aec4ull
#define RENDER_CAMERA_VIEW 0xc74d7c8ull
#define GAME_GFX_CALC 0x9364490ull
#define GSYS_GLOBAL_SLOT 0xdf25148ull
#define SCENE_RESET 0xc6db710ull
#define ACTOR_CALC2 0x91d3db0ull
#define ACTOR_AFTER_CALC2 0x91d3ee4ull
#define ACTOR_SPECIAL_CALC2 0x932a8acull
/* The actor manager's base-proc scheduling: (manager, frame info, phase mask w2, ...). The Actor module's per-frame
   job calls it with every phase (0xf). The game's own split mode (actor module byte +0x133 bit 0) calls phase 0 alone
   once per simulation step (0xccddbb0, between catch-up steps) and phase 1 alone once per frame (0xccdc740) */
#define ACTOR_SCHEDULE 0xcc87220ull
#define ACTOR_MODULE_VTABLE 0xdf10cb0ull
/* gsys's model, its virtual at +0x2b8: (model, const sead::Matrix34f* rotation and translation, row major, const
   sead::Vector3f* scale). It scales the rotation, stores the result as the g3d model's base matrix (four columns)
   and calculates the skeleton's world matrices from it at once (nn::g3d's CalculateWorld, 0x8ae4e70). The actors
   call it on every frame, extra ones included (2026-10-26 call census: 72 calls a frame, 61 skeletons, in step
   and extra frames alike), with the transform of their last step */
#define MODEL_SET_MTX 0xc6a350cull
/* Model virtual +0x2c0: material/bounds/skinning and visual animation preparation.
   Repeating an actor or UI task to reach this method also repeats game logic. */
#define MODEL_CALC 0xc6a3658ull
#define MODEL_SLOTS 4096u
/* gsys's animation advance: (the model's animations, the model, s0 the frames to advance). The model's per-frame
   calculation passes its frame delta, one 60 Hz step a frame since the 30 FPS alternation is cleared; the binds
   pass 0. Every frame drawn advances the skeletal, material and visibility animations by it, extra frames too:
   at 100 frames a second they played 100/60 times too fast (2026-10-26, the shoal) */
#define ANIM_ADVANCE 0xc68f330ull
/* The per-model "needs its calculation" test of the model walker 0xc6945c0 (guard word `stp x29, x30, [sp, #-0x20]!`). The
   walker takes the model's owner from [model+0x40] when the model has one animation set (u16 at +0x288 is 1) and
   reads through it. */
#define MODEL_READY 0xc687250ull
/* The Effect module's calculation: (module, the frame's time record). It adds `int(delta * the game's step
   rate)` to its own clock at +0x118 (`fcvtzs` at 0xcd59f24 drops the fraction). */
#define PARTICLE_ANIM 0x8a5df50ull
/* a ui2d layout animation that advances by a count of drawn frames, with its object as the argument */
#define UI2D_FRAME_ANIM 0x93427d0ull
#define EFFECT_CALC 0xcd59b70ull
#define CALC_SLOTS 64u
#define JOB_SLOTS 2048
static const u64 executors[] = {
    0xcda24e0, 0x9367870, 0xc7b56f0, 0xcda23a0, 0xcce1080, 0xcce119c, 0xccdd6d0,
    0xccdd0a0, 0xccdd7a0, 0xce02050, 0x9366800, 0x95fb100, 0x9600cac, 0xcda2440
};
typedef struct {
    u64 object, calls, skips;
    u32 role;
    int simulation, run;
    /* frame_trace: the frame time that the job read on each call, to compare its advance with real time */
    double delta_sum;
    u64 delta_calls;
    double seen_sum;
    u64 seen_calls;
    u64 time_object;
    u64 executor;
    InkypaintFrameSample sample;
    u64 frame;
    char name[65];
} FrameJob;
typedef struct {
    u64 object, frame, tick;
    u32 index;
    u64 projection_hash;
    float previous[12], current[12];
    int history;
} FrameCamera;
typedef struct {
    u64 model, vtable, tick, frame;
    u64 skeleton;
    float previous[12], current[12], previous_scale[3], current_scale[3];
    int history;
} FrameModel;
static _Thread_local struct {
    InkypaintFrameSample sample;
    u64 owner, frame;
} t_frame;
static struct {
    GuestFn build_graph, module_calc, frame, calc, input_calc;
    GuestFn camera_view, scene_camera_view, render_camera_view, game_gfx_calc, scene_reset;
    GuestFn actor_schedule, actor_calc2, actor_after_calc2, actor_special_calc2;
    GuestFn model_set_mtx, model_calc, anim_advance, model_ready, particle_anim, ui2d_frame_anim;
    GuestFn execute[sizeof executors / sizeof *executors];
    PMutex lock;
    FrameJob jobs[JOB_SLOTS];
    InkypaintFrameClock clock;
    InkypaintFrameSample sample;
    FrameCamera cameras[128];
    u64 frame_serial, camera_calls, camera_blends, camera_changes, camera_inputs;
    u64 sampled_frames, logic_steps, extra_frames, discarded_steps;
    u64 report_ns;
    int target, trace, simulating, camera_enabled, plaza60;
    /* bisection switches for the plaza's horizontal line (environment, see inkypaint_framerate_init) */
    int keep_alternation, no_gate, no_gfx_hold;
    int effect_clock; /* frame_effect_clock=0: the effect modules take the game's frame time, as without the fix */
    char allow[1024]; /* frame_gate_allow: ",name,name," of gated jobs that run on every frame anyway ("*": all) */
    char extra[1024]; /* frame_gate_extra: ",name,name," of jobs gated though their graph's aren't */
    unsigned max_steps; /* frame_max_steps: a frame's simulation steps at most, 0 for the clock's (up to 6) */
    unsigned logic_hz;  /* frame_logic_hz: the game's clock slowed to this many steps a second (test only) */
    /* Native actor-manager frame setup and completion run per render; stateful
       SplActor callbacks and the special actor delegate stay on fixed ticks. */
    int actor_render;
    u64 actor_phase_frames, actor_split_frames, actor_calls[3], actor_skips[3];
    int model_enabled; /* models' transforms interpolated between steps (frame_model_interp=0: off) */
    u64 model_prepares;
    u64 model_calls, model_blends, model_jumps;
    /* each animated model's game time at its last advance (tick and part of one): what it advances by next */
    struct { u64 anim, tick; float alpha; } anims[MODEL_SLOTS];
    int anim_enabled; /* INKYPAINT_ANIM_ADVANCE=0: animations advance a step every frame, as the game asks */
    u64 anim_calls;
    double anim_scale_sum;
    /* the game's frame time from the frame time object, and the game time it gave since the last report */
    u64 info, frame_delta;
    InkypaintFrameSample prev_sample;
    double frame_seconds;
    /* frame_trace: the particle hook's own time, and the sprite-sequence holds that it took */
    u64 particle_calls, particle_holds, particle_reversals;
    u64 ui2d_holds;
    u64 particle_dt_calls, particle_dt_extra_calls;
    double particle_dt_sum, particle_dt_extra;
    /* the effect calculation, and each module's game time at its last call: what its next one advances by */
    GuestFn effect_calc;
    struct { u64 module, tick; float alpha; } calcs[CALC_SLOTS];
    FrameModel models[MODEL_SLOTS];
    u64 module;
    struct { u64 address, hash; } seen[128];
    u32 nseen;
} g_framerate = {.lock = PMUTEX_INIT};

int inkypaint_framerate_target(void) { return g_framerate.target; }
int inkypaint_framerate_extra_frame(void) {
    if (!g_framerate.target || g_framerate.no_gate) return 0;
    return !__atomic_load_n(&g_framerate.simulating, __ATOMIC_RELAXED);
}
int inkypaint_framerate_phase(void) {
    if (t_frame.owner) return t_frame.sample.steps ? 1 : 2;
    if (!g_framerate.target || g_framerate.no_gate) return 0;
    return __atomic_load_n(&g_framerate.simulating, __ATOMIC_RELAXED) ? 3 : 4;
}
static FrameJob* find_job(u64 object) {
    u32 i = (u32)((object * 0x9e3779b97f4a7c15ull) >> 32) & (JOB_SLOTS - 1);
    for (u32 n = 0; n < JOB_SLOTS; n++, i = (i + 1) & (JOB_SLOTS - 1))
        if (!g_framerate.jobs[i].object || g_framerate.jobs[i].object == object) return &g_framerate.jobs[i];
    return NULL;
}
static int readable(u64 a, u64 size);
static void execute_job(CPU* c, u64 entry) {
    int run = 1;
    /* Nested executor calls need the parent's captured time too; dropping it
       would make model/animation hooks fall back to a newer global sample. */
    InkypaintFrameSample sample = t_frame.sample;
    u64 owner = t_frame.owner, frame = t_frame.frame;
    int every_frame = 0;
    pm_lock(&g_framerate.lock);
    FrameJob* job = find_job(c->x[0]);
    if (job && job->object) {
        run = !g_framerate.target || job->run;
        every_frame = !job->simulation;
        sample = job->sample;
        owner = job->object;
        frame = job->frame;
        if (run) job->calls++; else job->skips++;
    }
    pm_unlock(&g_framerate.lock);
    if (!run) { c->pc = c->x[30]; return; }
    /* The job's frame time sits at +0x10 of the job, and its head is that fixed delta and a 1.0 scale. */
    u64 info = readable(c->x[0] + 0x10, 8) ? gr64(c->x[0] + 0x10) : 0;

    /* The head has the game's fixed step on the first call, and the time that the frame wrote there on
       later calls. Learn the address on the first call. After that, the address is the proof that this
       object is the frame time. */
    if (info && g_framerate.info != info) {
        u32 bits = readable(info, 8) ? gr32(info) : 0;
        float d;
        memcpy(&d, &bits, 4);
        int known = readable(info, 8) && gr32(info + 4) == 0x3f800000;
        if (known && bits != 0x3c888989) known = d > 0 && d <= 0.1f;
        if (!known) info = 0;
    }
    if (info) g_framerate.info = info;
    int held = 0;
    /* frame_trace: the frame time that this job reads, to compute how much game time it advances in a second */
    if (g_framerate.trace && job && info && readable(info, 4)) {
        if (!job->time_object) job->time_object = info;
        u32 bits = gr32(info);
        float d;
        memcpy(&d, &bits, 4);
        if (d > 0 && d < 1) {
            job->delta_sum += d;
            job->delta_calls++;
        }
    }
    /* The game writes its fixed 1/60 back into the frame time during the frame, so a job that runs on each
       drawn frame got a whole step at each of them: at 200 frames a second its parts ran 3.3 times too fast.
       Give such a job the time of this drawn frame, and a fixed-step job one step of the game's clock. Put
       the game's value back after the call. */
    if (g_framerate.target && !g_framerate.no_gate && info && g_framerate.frame_delta) {
        u32 put = every_frame ? g_framerate.frame_delta : 0x3c888989;
        gw32(info, put);
        held = 1;
    }
    /* frame_trace: how much game time each job advances in a second, after the frame time above */
    if (g_framerate.trace && job && info && readable(info, 4)) {
        u32 bits = gr32(info);
        float d;
        memcpy(&d, &bits, 4);
        if (d > 0 && d < 1) {
            job->seen_sum += d;
            job->seen_calls++;
        }
    }
    InkypaintFrameSample before = t_frame.sample;
    u64 old_owner = t_frame.owner, old_frame = t_frame.frame;
    t_frame.sample = sample;
    t_frame.owner = owner;
    t_frame.frame = frame;
    for (u32 i = 0; i < sizeof executors / sizeof *executors; i++) {
        if (executors[i] != entry) continue;
        g_framerate.execute[i](c, entry);
        /* After the call the object has the game's value again, and on a step it is that step. The jobs
           that run on each drawn frame come after it, so leave the time of this drawn frame there. */
        if (held) gw32(info, g_framerate.frame_delta);
        t_frame.sample = before;
        t_frame.owner = old_owner;
        t_frame.frame = old_frame;
        return;
    }
    fatal("Unknown task executor in frame diagnostics");
}
static void frame(CPU* c, u64 entry) {
    pm_lock(&g_framerate.lock);
    g_framerate.frame_serial++;
    /* Sample before SysCalc refreshes physical input, not later in AppCalc.
       Otherwise render-only frames consume edges that the menu never sees. */
    __atomic_store_n(&g_framerate.simulating, 1, __ATOMIC_RELAXED);
    if (g_framerate.target && !g_framerate.no_gate) {
        /* INKYPAINT_LOGIC_HZ=30 slows the game to half speed so that every other frame is an extra one: the
           extra frames' problems show at once instead of a few times a minute */
        u64 now = guest_ns();
        if (g_framerate.logic_hz) now = now / 60 * g_framerate.logic_hz;
        InkypaintFrameSample sample = inkypaint_frame_sample(&g_framerate.clock, now);
        if (g_framerate.max_steps && sample.steps > g_framerate.max_steps) sample.steps = g_framerate.max_steps;
        g_framerate.sampled_frames++;
        g_framerate.logic_steps += sample.steps;
        g_framerate.extra_frames += sample.steps == 0;
        g_framerate.discarded_steps += sample.discarded;
        g_framerate.prev_sample = g_framerate.sample;
        g_framerate.sample = sample;
        __atomic_store_n(&g_framerate.simulating, sample.steps > 0, __ATOMIC_RELAXED);
    }
    pm_unlock(&g_framerate.lock);
    if (g_framerate.target && !g_framerate.keep_alternation) {
        *(u8*)GP(c->x[0] + 0x222) &= (u8)~3u;
        gw32(c->x[0] + 0x88, 0);
    }
    /* The game's frame time is the fixed 1/60 of a step, and every system that runs once per drawn frame
       advances by it: at 200 frames a second the particles, the effects and the UI ran 3.3 times too fast.
       Put the real time since the previous frame there instead. The fixed-step jobs get one step back.
       The game writes its own step into this object during the frame, so this runs again for each job. */
    g_framerate.frame_delta = 0;
    u64 info = g_framerate.info;
    InkypaintFrameSample cur = g_framerate.sample, prev = g_framerate.prev_sample;
    if (g_framerate.target && !g_framerate.no_gate && info && readable(info, 8) &&
        gr32(info + 4) == 0x3f800000 && !cur.reset && cur.tick && prev.tick) {
        float since = (float)(cur.tick - prev.tick) + cur.alpha - prev.alpha;
        if (since > 0 && since <= 6) {
            float delta = since / 60.f;
            u32 bits;
            memcpy(&bits, &delta, 4);
            gw32(info, bits);
            g_framerate.frame_delta = bits;
            g_framerate.frame_seconds += delta;
        }
    }
    g_framerate.frame(c, entry);
    u64 now = plat_ns();
    if (!g_framerate.report_ns) g_framerate.report_ns = now;
    if (now - g_framerate.report_ns >= 5000000000ull) {
        double seconds = (double)(now - g_framerate.report_ns) / 1e9;
        /* the interval ends below, and the lines after it still name the rate of the frames */
        double updates = g_framerate.sampled_frames / seconds;
        pm_lock(&g_framerate.lock);
        if (g_framerate.target)
            LOG("frame-clock: %.2f render updates/s, %.2f logic steps/s, the frame time %.2f s, %llu render-only, %llu discarded after stalls\n",
                g_framerate.sampled_frames / seconds, g_framerate.logic_steps / seconds, g_framerate.frame_seconds,
                (unsigned long long)g_framerate.extra_frames, (unsigned long long)g_framerate.discarded_steps);
        g_framerate.frame_seconds = 0;
        g_framerate.sampled_frames = g_framerate.logic_steps = g_framerate.extra_frames = g_framerate.discarded_steps = 0;
        for (u32 i = 0; i < JOB_SLOTS; i++) {
            FrameJob* job = &g_framerate.jobs[i];
            if (job->object && (job->calls || job->skips) && (job->name[0] || job->simulation)) {
                if (g_framerate.trace && job->delta_calls)
                    LOG("frame-audit: %s role=%s graph=%x %.2f calls/s, %llu gated, %.5f s given, %.5f s seen, %.2f of the game's pace, time=%llx exec=%llx\n",
                        job->name[0] ? job->name : "(unnamed)",
                        job->simulation ? "gated graph task" : "render preparation", job->role,
                        job->calls / seconds, (unsigned long long)job->skips,
                        job->delta_sum / (double)job->delta_calls,
                        job->seen_calls ? job->seen_sum / (double)job->seen_calls : 0,
                        job->calls / seconds * (job->seen_calls ? job->seen_sum / (double)job->seen_calls : 0),
                        (unsigned long long)job->time_object, (unsigned long long)job->executor);
                else if (g_framerate.trace)
                    LOG("frame-audit: %s role=%s graph=%x %.2f calls/s, %llu gated, exec=%llx\n",
                        job->name[0] ? job->name : "(unnamed)",
                        job->simulation ? "gated graph task" : "render preparation", job->role,
                        job->calls / seconds, (unsigned long long)job->skips,
                        (unsigned long long)job->executor);
                else
                    LOG("frame-audit: %s role=%s graph=%x %.2f calls/s, %llu gated\n",
                        job->name[0] ? job->name : "(unnamed)",
                        job->simulation ? "gated graph task" : "render preparation", job->role, job->calls / seconds,
                        (unsigned long long)job->skips);
            }
            job->calls = job->skips = 0;
            job->delta_sum = 0;
            job->delta_calls = 0;
            job->seen_sum = 0;
            job->seen_calls = 0;
            job->time_object = 0;
        }
        if (g_framerate.actor_render)
            LOG("frame-actors: extra frames: %llu cut to actor phase 1, %llu in the split mode's phase 1 already\n",
                (unsigned long long)g_framerate.actor_phase_frames, (unsigned long long)g_framerate.actor_split_frames);
        g_framerate.actor_phase_frames = g_framerate.actor_split_frames = 0;
        if (g_framerate.trace && g_framerate.actor_render)
            for (u32 i = 0; i < 3; i++) {
                LOG("frame-actor-state: leaf=%u %llu fixed-step calls, %llu extra-frame calls suppressed\n",
                    i, (unsigned long long)g_framerate.actor_calls[i], (unsigned long long)g_framerate.actor_skips[i]);
                g_framerate.actor_calls[i] = g_framerate.actor_skips[i] = 0;
            }
        if (g_framerate.target)
            LOG("frame-camera: %llu entries, %llu copies, %llu interpolated, %llu conflicting samples\n",
                (unsigned long long)g_framerate.camera_inputs,
                (unsigned long long)g_framerate.camera_calls, (unsigned long long)g_framerate.camera_blends,
                (unsigned long long)g_framerate.camera_changes);
        g_framerate.camera_calls = g_framerate.camera_blends = g_framerate.camera_changes = 0;
        g_framerate.camera_inputs = 0;
        if (g_framerate.model_enabled)
            LOG("frame-models: %llu transforms, %llu interpolated, %llu discontinuities\n", (unsigned long long)g_framerate.model_calls,
                (unsigned long long)g_framerate.model_blends, (unsigned long long)g_framerate.model_jumps);
        LOG("frame-model-preparation: %llu native per-view render preparations\n",
            (unsigned long long)g_framerate.model_prepares);
        g_framerate.model_prepares = 0;
        g_framerate.model_calls = g_framerate.model_blends = g_framerate.model_jumps = 0;
        if (g_framerate.anim_enabled && g_framerate.anim_calls)
            LOG("frame-anims: %llu advances, by %.3f of the game's delta on average\n",
                (unsigned long long)g_framerate.anim_calls, g_framerate.anim_scale_sum / (double)g_framerate.anim_calls);
        if (g_framerate.trace && g_framerate.particle_calls)
            LOG("frame-particles: %llu updates, %llu held, %llu walked back, their sequences advance %.1f a "
                "second at %.2f render updates/s, the time %.4f steps a call and %.4f on a held frame\n",
                (unsigned long long)g_framerate.particle_calls, (unsigned long long)g_framerate.particle_holds,
                (unsigned long long)g_framerate.particle_reversals,
                (double)(g_framerate.particle_calls - g_framerate.particle_holds) / seconds, updates,
                g_framerate.particle_dt_calls
                    ? g_framerate.particle_dt_sum / (double)g_framerate.particle_dt_calls : 0,
                g_framerate.particle_dt_extra_calls
                    ? g_framerate.particle_dt_extra / (double)g_framerate.particle_dt_extra_calls : 0);
        g_framerate.particle_dt_sum = g_framerate.particle_dt_extra = 0;
        g_framerate.particle_dt_calls = g_framerate.particle_dt_extra_calls = 0;
        if (g_framerate.trace && g_framerate.ui2d_holds)
            LOG("frame-ui2d: %llu drawn frames repeated the last step's pose\n",
                (unsigned long long)g_framerate.ui2d_holds);
        g_framerate.ui2d_holds = 0;
        g_framerate.particle_calls = g_framerate.particle_holds = g_framerate.particle_reversals = 0;
        g_framerate.anim_calls = 0;
        g_framerate.anim_scale_sum = 0;
        pm_unlock(&g_framerate.lock);
        g_framerate.report_ns = now;
    }
}
static void calc(CPU* c, u64 entry) {
    if (g_framerate.target) gw32(c->x[0] + 0x2cc, 1);
    g_framerate.calc(c, entry);
}
static int readable(u64 a, u64 size) {
    MemBlock b;
    if (!a || a >= AS_SIZE || size > AS_SIZE - a) return 0;
    mem_query(a, &b);
    return (b.perm & PERM_R) && a >= b.addr && size <= b.size - (a - b.addr);
}
static int name_at(u64 a, char out[65]) {
    if (!readable(a, 64)) return 0;
    for (unsigned i = 0; i < 64; i++) {
        u8 c = *(const u8*)GP(a + i);
        out[i] = (char)c;
        if (!c) return i > 2;
        if (c < 32 || c > 126) return 0;
    }
    out[64] = 0;
    return 1;
}
static void inspect_graph(u64 graph, u64 caller) {
    if (!readable(graph, 0x40)) return;
    u32 count = gr32(graph + 8);
    u64 array = gr64(graph + 0x10), hash = 0xcbf29ce484222325ull;
    if (count > 512 || !readable(array, (u64)count * 8)) return;
    for (u32 i = 0; i < count; i++) hash = (hash ^ gr64(array + i * 8)) * 0x100000001b3ull;
    int seen = 0;
    u32 role = 0;
    if (g_framerate.module && readable(g_framerate.module, 0x4f8))
        for (u32 off = 0x4c8; off <= 0x4e0; off += 8)
            if (gr64(g_framerate.module + off) == graph) role = off;
    if (g_framerate.target && !role && count) fatal("Unrecognized graph in experimental frame scheduler");
    for (u32 i = 0; i < count; i++) {
        u64 desc = gr64(array + i * 8);
        if (!readable(desc, 24)) continue;
        u64 object = gr64(desc + 8);
        if (!readable(object, 16)) continue;
        if (g_framerate.target) {
            u64 vt = gr64(object);
            int known = 0;
            if (readable(vt, 24))
                for (u32 n = 0; n < sizeof executors / sizeof *executors; n++)
                    if (gr64(vt + 16) == executors[n]) known = 1;
            if (!known) fatal("Unrecognized task executor in experimental frame scheduler");
        }
        FrameJob* job = find_job(object);
        if (!job) fatal("Frame task registry exhausted");
        if (!job->object) job->object = object;
        /* Refresh after address reuse. A name is diagnostic, never an object-lifetime identifier. */
        if (!name_at(gr64(object + 8), job->name)) job->name[0] = 0;
        job->role = role;
        job->executor = gr64(gr64(object) + 16);
        job->simulation = inkypaint_frame_simulation_job(role, job->name, gr64(gr64(object) + 16));
        /* The Actor module job fills each frame's actor work, which the render graph then runs: an extra frame
           without it draws without the actors' per-frame work (the plaza's flash). It runs on every frame, and on an
           extra one actor_schedule keeps it to phase 1, the way the game's split mode runs a frame */
        if (g_framerate.actor_render && readable(object, 8) && gr64(object) == ACTOR_MODULE_VTABLE) job->simulation = 0;
        if (job->name[0] && (g_framerate.allow[0] || g_framerate.extra[0])) {
            char key[68];
            snprintf(key, sizeof key, ",%s,", job->name);
            if (g_framerate.extra[0] && strstr(g_framerate.extra, key)) job->simulation = 1;
            if (g_framerate.allow[0] && (!strcmp(g_framerate.allow, ",*,") || strstr(g_framerate.allow, key)))
                job->simulation = 0;
        }
        /* jobs with no name are allowed as "unnamed" (or by "*"), for the bisection */
        if (!job->name[0] && g_framerate.allow[0] && (strstr(g_framerate.allow, ",unnamed,") || !strcmp(g_framerate.allow, ",*,")))
            job->simulation = 0;
        /* and they are gated as "unnamed" too: a render-only frame then advances nothing that a graph runs */
        if (!job->name[0] && g_framerate.extra[0] && (strstr(g_framerate.extra, ",unnamed,") || !strcmp(g_framerate.extra, ",*,")))
            job->simulation = 1;
        job->run = !job->simulation || g_framerate.simulating;
        job->sample = g_framerate.sample;
        job->frame = g_framerate.frame_serial;
    }
    if (!g_framerate.trace) return;
    for (u32 i = 0; i < g_framerate.nseen; i++)
        if (g_framerate.seen[i].address == graph && g_framerate.seen[i].hash == hash) seen = 1;
    if (seen || g_framerate.nseen == 128) return;
    g_framerate.seen[g_framerate.nseen].address = graph;
    g_framerate.seen[g_framerate.nseen++].hash = hash;
    LOG("frame-graph: graph=%llx caller=%llx jobs=%u edges=%u module=%llx\n",
        (unsigned long long)graph, (unsigned long long)caller, count, gr32(graph + 0x30),
        (unsigned long long)g_framerate.module);
    if (g_framerate.module && readable(g_framerate.module, 0x4f8))
        for (u32 off = 0x4c8; off <= 0x4e0; off += 8)
            if (gr64(g_framerate.module + off) == graph) LOG("frame-graph-role: module+%x\n", off);
    for (u32 i = 0; i < count; i++) {
        u64 desc = gr64(array + i * 8);
        if (!readable(desc, 24)) continue;
        u64 job = gr64(desc + 8), vt = readable(job, 16) ? gr64(job) : 0;
        LOG("frame-job: %u desc=%llx id=%u flags=%x job=%llx vt=%llx", i,
            (unsigned long long)desc, gr16(desc), gr32(desc + 4), (unsigned long long)job,
            (unsigned long long)vt);
        if (readable(vt, 32)) LOG(" methods=%llx,%llx,%llx,%llx",
            (unsigned long long)gr64(vt), (unsigned long long)gr64(vt + 8),
            (unsigned long long)gr64(vt + 16), (unsigned long long)gr64(vt + 24));
        LOG("\n");
        if (!readable(job, 0x80)) continue;
        for (u32 off = 8; off < 0x80; off += 8) {
            char name[65];
            if (name_at(gr64(job + off), name)) LOG("frame-job-name: %u +%x %s\n", i, off, name);
        }
    }
}
static void build_graph(CPU* c, u64 entry) {
    pm_lock(&g_framerate.lock);
    inspect_graph(c->x[1], c->x[30]);
    pm_unlock(&g_framerate.lock);
    g_framerate.build_graph(c, entry);
}
static void input_calc(CPU* c, u64 entry) {
    if (g_framerate.target && !g_framerate.no_gate && !__atomic_load_n(&g_framerate.simulating, __ATOMIC_RELAXED)) {
        c->pc = c->x[30];
        return;
    }
    g_framerate.input_calc(c, entry);
}
/* Phase 1 of the native actor schedule contains both stateful callbacks and
   frame completion. Keep the latter: skipping the entire phase leaves render
   eligibility from the wrong native frame and makes models disappear. These
   three leaves advance actor state (including loading/destruction), so they
   must share the same fixed-step decision as input, AI and the UI graphs. */
static void actor_calc2(CPU* c, u64 entry) {
    unsigned index = entry == ACTOR_AFTER_CALC2 ? 1 : entry == ACTOR_SPECIAL_CALC2 ? 2 : 0;
    int run = !g_framerate.target || g_framerate.no_gate ||
              __atomic_load_n(&g_framerate.simulating, __ATOMIC_RELAXED);
    if (g_framerate.trace) {
        pm_lock(&g_framerate.lock);
        if (run) g_framerate.actor_calls[index]++; else g_framerate.actor_skips[index]++;
        pm_unlock(&g_framerate.lock);
    }
    if (!run) {
        c->pc = c->x[30];
        return;
    }
    GuestFn original = index == 1 ? g_framerate.actor_after_calc2 :
                       index == 2 ? g_framerate.actor_special_calc2 : g_framerate.actor_calc2;
    original(c, entry);
}
/* A UI preview submits its models on fixed UI updates. Native graphics still
   resets/consumes scene lists on every render. On an extra frame, use GSYS's
   existing completed-scene path: it retains submissions, removes ineligible
   actors and refreshes native flags. Never force readiness or reopen/append a
   closed list. Fixed frames keep ordinary reset/registration and scene lifetime. */
static void scene_reset(CPU* c, u64 entry) {
    if (g_framerate.target && !g_framerate.no_gate &&
        !__atomic_load_n(&g_framerate.simulating, __ATOMIC_RELAXED) &&
        readable(c->x[0], 0x54c9) && (*(const u8*)GP(c->x[0] + 0x54c8) & 1))
        c->x[1] = 1;
    g_framerate.scene_reset(c, entry);
}
/* The plaza is a 30 FPS scene of the game: bit 0 of the GSys flags word at [[0xdf288e0]]+0x458 is what it sets (at 0x959f10c
   and 0xba5bf04, `orr w9, w10, w9`) to split the actors' work over two alternating frames, and smooth motion's frame logic
   does not follow that split: the other players never appeared and the squids stood still, their hitboxes moving. Coxxs's
   60 FPS patch for 11.3.0 stops the two instructions from setting it. Cleared here before each calc instead, which runs
   the plaza as the hall (INKYPAINT_PLAZA60=0 leaves it to the game). */
static void plaza60_clear(void) {
    static int said;
    u64 slot = readable(0xdf288e0ull, 8) ? gr64(0xdf288e0ull) : 0;
    u64 object = slot && readable(slot, 8) ? gr64(slot) : 0;
    u32 flags;
    if (!object || !readable(object + 0x458, 4)) return;
    flags = gr32(object + 0x458);
    if (!(flags & 1)) return;
    gw32(object + 0x458, flags & ~1u);
    if (!said++) LOG("framerate: the game's 30 FPS scene flag is cleared each frame, the plaza runs at 60 as the hall does\n");
}
static void module_calc(CPU* c, u64 entry) {
    if (g_framerate.plaza60) plaza60_clear();
    pm_lock(&g_framerate.lock);
    g_framerate.module = c->x[0];
    if (g_framerate.target && !g_framerate.no_gate) {
        InkypaintFrameSample sample = g_framerate.sample;
        /* Preserve the native graph joins and six-step catch-up path. An extra render frame still builds the
           graphs, but their registered simulation callbacks return without advancing the game. */
        gw32(c->x[0] + 0x4fc, sample.steps ? sample.steps : 1);
    }
    pm_unlock(&g_framerate.lock);
    g_framerate.module_calc(c, entry);
}
/* Sample the authoritative view input, before the engine builds inverse matrices, GPU camera data and culling
   planes. Editing the completed view-info object leaves some of those products from a different camera pose. */
static int camera_sample(u64 object, u32 index, u64 projection, u64 source, float result[12]) {
    if (!g_framerate.target || !g_framerate.camera_enabled || !readable(source, 48) || !readable(projection, 64))
        return 0;
    float current[12], view[12], interpolated[12], q[4];
    for (u32 i = 0; i < 12; i++) {
        u32 bits = gr32(source + i*4);
        memcpy(&view[i], &bits, 4);
    }
    if (!inkypaint_camera_rotation(view, q)) return 0;
    inkypaint_camera_inverse(current, view);
    u64 hash = 0xcbf29ce484222325ull;
    for (u32 i = 0; i < 16; i++) hash = (hash ^ gr32(projection + i*4)) * 0x100000001b3ull;
    pm_lock(&g_framerate.lock);
    /* a hooked job's sample, else the frame's (some scenes set their camera from threads no hooked job runs on) */
    InkypaintFrameSample sample = t_frame.owner ? t_frame.sample : g_framerate.sample;
    u64 now_frame = t_frame.owner ? t_frame.frame : g_framerate.frame_serial;
    g_framerate.camera_calls++;
    FrameCamera* camera = NULL;
    FrameCamera* oldest = &g_framerate.cameras[0];
    for (u32 i = 0; i < sizeof g_framerate.cameras / sizeof *g_framerate.cameras; i++) {
        FrameCamera* slot = &g_framerate.cameras[i];
        if (slot->object == object && slot->index == index) camera = slot;
        if (slot->frame < oldest->frame) oldest = slot;
    }
    if (!camera) {
        camera = oldest;
        memset(camera, 0, sizeof *camera);
        camera->object = object;
        camera->index = index;
    }
    if (camera->projection_hash != hash || sample.reset || camera->frame + 1 < now_frame ||
        camera->tick > sample.tick || camera->tick + 1 < sample.tick) camera->history = 0;
    if (camera->tick != sample.tick) {
        memcpy(camera->previous, camera->current, sizeof current);
        camera->history = camera->frame && camera->projection_hash == hash &&
                          camera->tick + 1 == sample.tick && !sample.reset &&
                          camera->frame + 1 >= now_frame;
        camera->tick = sample.tick;
        memcpy(camera->current, current, sizeof current);
    } else if (sample.steps && memcmp(camera->current, current, sizeof current)) {
        camera->history = 0;
        g_framerate.camera_changes++;
        memcpy(camera->current, current, sizeof current);
    }
    camera->frame = now_frame;
    camera->projection_hash = hash;
    int blend = camera->history && !inkypaint_camera_cut(camera->previous, camera->current) &&
                inkypaint_camera_blend(interpolated, camera->previous, camera->current, sample.alpha);
    if (blend) g_framerate.camera_blends++;
    pm_unlock(&g_framerate.lock);
    if (blend) inkypaint_camera_inverse(result, interpolated);
    return blend;
}
/* A model's transform between its last two steps' (row-major 3x4, scale apart). Rotations go the short way when
   both are rotations; a transform that isn't one (sheared, reflected) only moves, when its 3x3 part stayed the same.
   Abrupt changes (a respawn, a teleport) show the current transform: inkypaint_camera_blend's limits */
static int model_blend(float out[12], float out_scale[3], const FrameModel* m, float alpha) {
    if (inkypaint_camera_blend(out, m->previous, m->current, alpha)) {
    } else {
        float distance = 0;
        for (u32 i = 0; i < 12; i++)
            if (i % 4 != 3 && m->previous[i] != m->current[i]) return 0;
        for (u32 i = 3; i < 12; i += 4) distance += (m->current[i] - m->previous[i]) * (m->current[i] - m->previous[i]);
        if (!isfinite(distance) || distance > 10000) return 0;
        for (u32 i = 0; i < 12; i++)
            out[i] = i % 4 == 3 ? m->previous[i] + (m->current[i] - m->previous[i]) * alpha : m->current[i];
    }
    for (u32 i = 0; i < 3; i++) {
        out_scale[i] = m->previous_scale[i] + (m->current_scale[i] - m->previous_scale[i]) * alpha;
        if (!isfinite(out_scale[i])) return 0;
    }
    return 1;
}
static FrameModel* find_model(u64 model) {
    u32 start = (u32)((model * 0x9e3779b97f4a7c15ull) >> 40) & (MODEL_SLOTS - 1);
    FrameModel* oldest = NULL;
    for (u32 n = 0; n < 16; n++) {
        FrameModel* slot = &g_framerate.models[(start + n) & (MODEL_SLOTS - 1)];
        if (slot->model == model) return slot;
        if (!oldest || !slot->model || (oldest->model && slot->frame < oldest->frame)) oldest = slot;
    }
    memset(oldest, 0, sizeof *oldest);
    oldest->model = model;
    return oldest;
}
/* The frame's own sample (module_calc's, set before any of its jobs run): the actors' workers aren't hooked jobs */
static void model_set_mtx(CPU* c, u64 entry) {
    float matrix[12], scale[3], out[12], out_scale[3];
    int blend = 0;
    if (!g_framerate.target || !g_framerate.model_enabled || !readable(c->x[1], 48) || !readable(c->x[2], 12)) {
        g_framerate.model_set_mtx(c, entry);
        return;
    }
    for (u32 i = 0; i < 12; i++) {
        u32 bits = gr32(c->x[1] + i*4);
        memcpy(&matrix[i], &bits, 4);
    }
    for (u32 i = 0; i < 3; i++) {
        u32 bits = gr32(c->x[2] + i*4);
        memcpy(&scale[i], &bits, 4);
    }
    pm_lock(&g_framerate.lock);
    InkypaintFrameSample sample = t_frame.owner ? t_frame.sample : g_framerate.sample;
    u64 frame = t_frame.owner ? t_frame.frame : g_framerate.frame_serial;
    FrameModel* m = find_model(c->x[0]);
    g_framerate.model_calls++;
    u64 vtable = readable(c->x[0], 8) ? gr64(c->x[0]) : 0;
    u64 skeleton = readable(c->x[0], 0x140) ? gr64(c->x[0] + 0x138) : 0;
    if (m->vtable != vtable || m->skeleton != skeleton || m->frame + 8 < frame || m->tick > sample.tick) {
        m->history = 0;
        m->tick = 0;
    }
    m->vtable = vtable;
    m->skeleton = skeleton;
    int capture = inkypaint_frame_capture(sample.steps, m->tick != 0);
    if (capture && m->tick != sample.tick) {
        /* a new step: its transform becomes the current one, the last one the previous, if they're consecutive */
        m->history = m->tick && m->tick + 1 == sample.tick && !sample.reset && m->frame + 8 >= frame;
        memcpy(m->previous, m->current, sizeof matrix);
        memcpy(m->previous_scale, m->current_scale, sizeof scale);
        m->tick = sample.tick;
    }
    /* the same step's transform set again (attachments set after their parents) replaces the current one */
    if (capture) {
        memcpy(m->current, matrix, sizeof matrix);
        memcpy(m->current_scale, scale, sizeof scale);
    }
    m->frame = frame;
    if (m->history) {
        blend = model_blend(out, out_scale, m, sample.alpha);
        if (blend) g_framerate.model_blends++; else g_framerate.model_jumps++;
    }
    pm_unlock(&g_framerate.lock);
    if (!blend) {
        g_framerate.model_set_mtx(c, entry);
        return;
    }
    /* copies on the guest stack: the actor's own transform stays as its step left it. The function copies both
       into the model and keeps no reference to them */
    u64 sp = c->x[31];
    c->x[31] -= 64;
    c->x[1] = c->x[31];
    c->x[2] = c->x[31] + 48;
    for (u32 i = 0; i < 12; i++) {
        u32 bits;
        memcpy(&bits, &out[i], 4);
        gw32(c->x[1] + i*4, bits);
    }
    for (u32 i = 0; i < 3; i++) {
        u32 bits;
        memcpy(&bits, &out_scale[i], 4);
        gw32(c->x[2] + i*4, bits);
    }
    g_framerate.model_set_mtx(c, entry);
    c->x[31] = sp;
}
/* GSYS owns buffer rotation and native render preparation per invocation.
   Never replay a saved render context or deduplicate by simulation tick/model.
   Different views/buffer rotations can legitimately prepare the same model in
   one render. Animation's own time hook handles zero elapsed time. */
static void model_calc(CPU* c, u64 entry) {
    pm_lock(&g_framerate.lock);
    g_framerate.model_prepares++;
    pm_unlock(&g_framerate.lock);
    g_framerate.model_calc(c, entry);
}
static float float_argument(CPU* c, u32 index) {
    u32 bits = SNX_VS(c->v[index], 0);
    float value;
    memcpy(&value, &bits, 4);
    return value;
}
static void anim_advance(CPU* c, u64 entry) {
    float delta = float_argument(c, 0);
    if (g_framerate.target && g_framerate.anim_enabled && delta > 0 && isfinite(delta)) {
        pm_lock(&g_framerate.lock);
        /* by the game time since this model last advanced: right whichever frames call it, extra ones or not */
        InkypaintFrameSample sample = t_frame.owner ? t_frame.sample : g_framerate.sample;
        u32 start = (u32)((c->x[0] * 0x9e3779b97f4a7c15ull) >> 40) & (MODEL_SLOTS - 1), slot = start;
        for (u32 n = 0; n < 16; n++) {
            u32 i = (start + n) & (MODEL_SLOTS - 1);
            if (g_framerate.anims[i].anim == c->x[0]) { slot = i; break; }
            if (!g_framerate.anims[i].anim || g_framerate.anims[i].tick + 120 < sample.tick) slot = i;
        }
        float scale = 1;
        if (g_framerate.anims[slot].anim == c->x[0] && !sample.reset) {
            float since = (float)(sample.tick - g_framerate.anims[slot].tick) + sample.alpha - g_framerate.anims[slot].alpha;
            scale = since < 0 ? 0 : since > 6 ? 6 : since;
        }
        g_framerate.anims[slot].anim = c->x[0];
        g_framerate.anims[slot].tick = sample.tick;
        g_framerate.anims[slot].alpha = sample.alpha;
        g_framerate.anim_calls++;
        g_framerate.anim_scale_sum += scale;
        float scaled = delta * scale;
        pm_unlock(&g_framerate.lock);
        u32 bits;
        memcpy(&bits, &scaled, 4);
        SNX_VSET_S(c->v[0], 0, bits);
    }
    g_framerate.anim_advance(c, entry);
}
/* The per-particle animation (0x8a5df50) takes its time in s0, counted in steps of the game's 60 Hz logic:
   the caller gives one whole step for each drawn frame, so a particle loses one step of its life for each
   frame that the machine draws. The life ratio at particle+0x78 rises by that time over the life in
   [config+0xaac], and the size and the alpha follow the same time, so at 300 frames a second everything a
   particle does runs five times too fast. A frame that carries no simulation step has no logic time: give
   it none. The sprite sequence index at particle+0xa90 also gets one more for each call, whatever its time,
   so take the game's one step back on such a frame. Both divisions of this time (0x8a5e3e0, 0x8a5e43c) use
   it as the numerator, so a zero is safe. */
static void particle_anim(CPU* c, u64 entry) {
    int extra = 0;
    if (g_framerate.target && !g_framerate.no_gate) extra = inkypaint_framerate_extra_frame();
    if (extra) SNX_VSET_S(c->v[0], 0, 0);
    if (g_framerate.trace) {
        float dt = float_argument(c, 0);
        g_framerate.particle_calls++;
        if (isfinite(dt) && dt >= 0) {
            g_framerate.particle_dt_sum += dt;
            g_framerate.particle_dt_calls++;
            if (extra) g_framerate.particle_dt_extra += dt, g_framerate.particle_dt_extra_calls++;
        }
    }
    u64 held = 0;
    u32 before = 0;
    if (extra) {
        u64 particle = c->x[0];
        /* the index and the count are 0x58 apart: one range covers the read and the write */
        if (readable(particle + 0xa90, 0x5c)) {
            u32 count = gr32(particle + 0xae8), index = gr32(particle + 0xa90);
            if (count > 1 && index < count) {
                gw32(particle + 0xa90, index ? index - 1 : count - 1);
                held = particle + 0xa90;
                before = index;
                if (g_framerate.trace) g_framerate.particle_holds++;
            }
        }
    }
    g_framerate.particle_anim(c, entry);
    /* the call puts the index back where it was. A different value means that it did not add one this time,
       and that the hold would walk the sequence back */
    if (held && g_framerate.trace && gr32(held) != before) g_framerate.particle_reversals++;
}
/* A ui2d layout animation that advances by a count of drawn frames (0x93427d0). The game's ui2d pass calls it
   once for each drawn frame, with the object in x0 (0x9362100), and the object counts the frames in a word at
   +0x57c. That count builds the whole pose: an angle of the count times the step that the layout node holds, a
   triangle wave from two more node fields, and the frame that each material animation evaluates, which is the
   flipbook of the layout. The function takes no time argument: the count is its only clock, so the animation runs
   at the drawn frame rate, and at 240 frames a second the loading screen's icon turns four times too fast.
   A frame that carries no simulation step shows the pose of the last step, so take one off the count before the
   call. The call reads the count and puts its own one back (0x9343104), which leaves the count where the step
   left it and repeats the pose. A count of one is left alone: the call reads zero as its first call and binds
   the panes again (0x934280c), so the hold never goes down to it.
   The hold is per object, because the object comes in x0. The class is the loading icon's (its setup loads the
   layout by name, 0x9341d1c), and the other per-frame updates of the same pass are other functions with their
   own counters (0x93cc740, 0x9264360), so this hook covers the objects of this class only. */
static void ui2d_frame_anim(CPU* c, u64 entry) {
    u64 object = c->x[0];
    if (inkypaint_framerate_extra_frame() && readable(object + 0x57c, 4)) {
        u32 frame = gr32(object + 0x57c);
        if (frame > 1) {
            gw32(object + 0x57c, frame - 1);
            if (g_framerate.trace) g_framerate.ui2d_holds++;
        }
    }
    g_framerate.ui2d_frame_anim(c, entry);
}
/* The job counts a frame for each of its calls in a word at +0x470 of its object. From that one word the
   game divides a 60 Hz seconds value into the GSYS state at +0xc34 and gives the same count to the graphics
   effect's phase calculation (0xb7082e0), which writes three animation phases at +0xc28, +0xc2c and +0xc30.
   That calculation has no vtable entry: the job calls it with one direct branch, so a hook on it never runs.
   An extra drawn frame must not count. Give the call the step's tick, so the game computes the phases and the
   seconds of the step, and put the serial one step further after it: the file records that a repeated serial
   makes render work reuse prepared state, so the serial still advances with every call. */
static void game_gfx_calc(CPU* c, u64 entry) {
    u64 counter = c->x[0] + 0x470;
    u32 saved = 0;
    int held = 0;
    if (g_framerate.target && !g_framerate.no_gfx_hold && t_frame.owner && readable(counter, 4)) {
        u32 tick = (u32)t_frame.sample.tick;
        if (tick) {
            saved = gr32(counter);
            gw32(counter, tick - 1);
            held = 1;
        }
    }
    g_framerate.game_gfx_calc(c, entry);
    if (held) gw32(counter, saved + 1);
    if (!g_framerate.target || g_framerate.no_gfx_hold || !t_frame.owner) return;
    u64 slot = readable(GSYS_GLOBAL_SLOT, 8) ? gr64(GSYS_GLOBAL_SLOT) : 0;
    u64 global = readable(slot, 8) ? gr64(slot) : 0;
    if (readable(global, 0xc38)) {
        /* tick is 0 on the first sample and after a clock reset: counting back from it would wrap the u64 */
        float seconds = ((float)(t_frame.sample.tick ? t_frame.sample.tick - 1 : 0) + t_frame.sample.alpha) / 60.f;
        u32 bits;
        memcpy(&bits, &seconds, sizeof bits);
        gw32(global + 0xc34, bits);
    }
}
/* The dispatcher calls an effect module's calculation 200 to 600 times a second, once for each drawn frame
   and once for each step, and each call adds the whole frame time to the module's clock. Give the module the
   game time since its own last calculation instead, as the animation hook does: the sum over a second is then
   one second whatever the frame rate. The call takes that time as a frame time and as a count of steps for the
   work that it drives. Both get the same elapsed time. The game's values are put back afterwards. */
static void effect_calc(CPU* c, u64 entry) {
    u64 module = c->x[0], arg = c->x[1];
    if (g_framerate.target && g_framerate.effect_clock && !g_framerate.no_gate && readable(arg, 8)) {
        InkypaintFrameSample sample = t_frame.owner ? t_frame.sample : g_framerate.sample;
        pm_lock(&g_framerate.lock);
        u32 start = (u32)((module * 0x9e3779b97f4a7c15ull) >> 40) & (CALC_SLOTS - 1), slot = start;
        for (u32 n = 0; n < 8; n++) {
            u32 i = (start + n) & (CALC_SLOTS - 1);
            if (g_framerate.calcs[i].module == module) {
                slot = i;
                break;
            }
            if (!g_framerate.calcs[i].module || g_framerate.calcs[i].tick + 120 < sample.tick) slot = i;
        }
        float since = 1;
        if (g_framerate.calcs[slot].module == module && !sample.reset) {
            since = (float)(sample.tick - g_framerate.calcs[slot].tick) + sample.alpha - g_framerate.calcs[slot].alpha;
            since = since < 0 ? 0 : since > 6 ? 6 : since;
        }
        g_framerate.calcs[slot].module = module;
        g_framerate.calcs[slot].tick = sample.tick;
        g_framerate.calcs[slot].alpha = sample.alpha;
        /* the call reads a frame time and a count of steps from its argument. The game gives one step for each
           drawn frame. Give the count of the game time since this module's last call, so the work that the count
           drives advances at 60 Hz whatever the frame rate. The delta above does the same for the clock. */
        float delta = since / 60.f;
        u32 bits, saved = gr32(arg), saved_scale = gr32(arg + 4);
        memcpy(&bits, &delta, 4);
        gw32(arg, bits);
        memcpy(&bits, &since, 4);
        gw32(arg + 4, bits);
        pm_unlock(&g_framerate.lock);
        g_framerate.effect_calc(c, entry);
        gw32(arg, saved);
        gw32(arg + 4, saved_scale);
        return;
    }
    g_framerate.effect_calc(c, entry);
}
static void actor_schedule(CPU* c, u64 entry) {
    /* an extra frame (no simulation step due) of the Actor module job: phase 1 alone, never the simulation's phase 0 */
    if (g_framerate.actor_render && g_framerate.target && t_frame.owner && !t_frame.sample.steps) {
        int whole = (c->x[2] & 0xf) == 0xf;
        if (whole) c->x[2] = 2;
        pm_lock(&g_framerate.lock);
        /* the plaza runs the split mode: its per-frame call is phase 1 already (mask 2) */
        if (whole) g_framerate.actor_phase_frames++;
        else g_framerate.actor_split_frames++;
        pm_unlock(&g_framerate.lock);
    }
    g_framerate.actor_schedule(c, entry);
}
static void camera_view(CPU* c, u64 entry) {
    float view[12];
    int scene = entry == SCENE_CAMERA_VIEW;
    GuestFn original = scene ? g_framerate.scene_camera_view : g_framerate.camera_view;
    float z_near = float_argument(c, 0), fovy = float_argument(c, 2), aspect = float_argument(c, 3);
    pm_lock(&g_framerate.lock);
    u64 inputs = ++g_framerate.camera_inputs;
    pm_unlock(&g_framerate.lock);
    if (g_framerate.trace && inputs <= 3)
        LOG("frame-camera-input: entry=%llx near=%g fovy=%g aspect=%g object=%llx index=%llu source=%llx projection=%llx\n",
            (unsigned long long)entry, z_near, fovy, aspect, (unsigned long long)c->x[0], (unsigned long long)c->x[1],
            (unsigned long long)c->x[2], (unsigned long long)c->x[3]);
    if (g_framerate.trace && inputs <= 3 && readable(c->x[2], 48)) {
        float m[12];
        memcpy(m, GP(c->x[2]), sizeof m);
        LOG("frame-camera-matrix: %g %g %g %g; %g %g %g %g; %g %g %g %g\n",
            m[0],m[1],m[2],m[3],m[4],m[5],m[6],m[7],m[8],m[9],m[10],m[11]);
    }
    /* UI previews and world views both need fresh render entries. Projection
       changes and the rigid-matrix checks handle cuts; near=1 is not a reliable
       UI discriminator, and excluded valid world cameras. */
    if (!camera_sample(c->x[0], (u32)c->x[1], c->x[3], c->x[2], view)) {
        original(c, entry);
        return;
    }
    /* A stack input copy leaves the simulation camera unchanged. The native routine copies all 48 input bytes
       into its render entry and retains no reference to this temporary matrix. */
    u64 sp = c->x[31];
    c->x[31] -= 64;
    c->x[2] = c->x[31];
    for (u32 i = 0; i < 12; i++) {
        u32 bits;
        memcpy(&bits, &view[i], 4);
        gw32(c->x[2] + i*4, bits);
    }
    original(c, entry);
    c->x[31] = sp;
}
/* The primary render-info path used by world and UI models takes a descriptor
   referring to an existing ViewInfo, rather than separate camera arguments. */
static void render_camera_view(CPU* c, u64 entry) {
    u64 object = c->x[0], descriptor = c->x[1];
    if (!readable(object, 0x440) || !readable(descriptor, 32)) {
        g_framerate.render_camera_view(c, entry);
        return;
    }
    u64 source = gr64(descriptor + 0x18), group = gr64(object + 0x438);
    u32 index = *(const u8*)GP(descriptor + 8);
    if (!readable(source, 0x164) || !readable(group, 0x28) || index >= gr32(group + 0x18)) {
        g_framerate.render_camera_view(c, entry);
        return;
    }
    pm_lock(&g_framerate.lock);
    g_framerate.camera_inputs++;
    pm_unlock(&g_framerate.lock);
    float view[12];
    if (!camera_sample(object, index, source + 0xc0, source, view)) {
        g_framerate.render_camera_view(c, entry);
        return;
    }
    u64 sp = c->x[31], data = (sp - 0x200) & ~15ull;
    c->x[31] = data;
    memcpy(GP(data), GP(source), 0x164);
    memcpy(GP(data), view, sizeof view);
    memcpy(GP(data + 0x180), GP(descriptor), 32);
    gw64(data + 0x198, data);
    c->x[1] = data + 0x180;
    g_framerate.render_camera_view(c, entry);
    c->x[31] = sp;
}
/* Playing online, the walker crashed on a model whose owner was null: a remote player's model not set up yet, or already
   taken down, reached on a frame that is not a fixed step (never with smooth motion off). Such a model has nothing to
   calculate, so it is answered as not ready: the walker counts it as skipped and goes on. The cause (which task leaves the
   model in that state) is not found. */
static void model_ready(CPU* c, u64 entry) {
    u64 model = c->x[0];
    if (model && readable(model, 0x28c) && (gr32(model + 0x288) & 0xffff) == 1 && gr64(model + 0x40) == 0) {
        c->x[0] = 0;
        c->pc = c->x[30];
        return;
    }
    g_framerate.model_ready(c, entry);
}
/* How a function hook works. g_disp has one entry for each 4-byte slot of the game's code range, and a guest
   call or branch to an address runs the entry of its slot when the entry is not null. hook() prepares the slot
   first: jit_code_changed() marks the code that a build compiled from the address stale, so the sites that
   called it directly resolve it again, and jit_wait() gives the original function, from the build's pack or
   from the runtime JIT. The wrapper takes its place in the slot, and it has the guest's own signature: c is
   the register state of the call (x0..x30, v0..v31, sp) and entry is the address that the guest called.
   The wrapper can read or change the argument registers before it calls the original through g_framerate.
   <name>, and the result registers after the call returns. The original returns through the guest, so a
   wrapper that answers the call itself must set c->pc = c->x[30] and must not call the original. Every hook
   in this file has that shape: the original does the work of the game, and the wrapper does the work of
   smooth motion around it. */
static GuestFn hook(u64 a, GuestFn wrapper) {
    jit_code_changed(a, 4);
    GuestFn original = jit_wait(a);
    if (original) g_disp[(a - g_code_lo) / 4] = wrapper;
    return original;
}
void inkypaint_framerate_init(void) {
    int tracing = g_settings.frame_trace;
    /* Smooth motion follows a numeric high-refresh cap; render_hz can override it for diagnostics. */
    long render_hz = g_settings.render_rate;
    int explicit_target = render_hz >= 60 && render_hz <= 240;
    int requested = explicit_target || g_settings.smooth_motion;
    if ((!tracing && !requested) || inkypaint_any_title() ||
        g_hle.kernel.title_id != INKYPAINT_TITLE_ID) return;
    if (BUILD_GRAPH < g_code_lo || MODULE_CALC >= g_code_hi ||
        gr32(BUILD_GRAPH) != 0xa9bc7bfd || gr32(MODULE_CALC) != 0xa9bd7bfd ||
        CALC < g_code_lo || CAMERA_VIEW >= g_code_hi || gr32(CAMERA_VIEW) != 0x39416008 || gr32(GAME_GFX_CALC) != 0xd10183ff || gr32(FRAME) != 0xa9be7bfd || gr32(CALC) != 0xfc1c0fea) {
        WARN("frame-graph: this executable does not match the graph inspection hooks\n");
        return;
    }
    static const u32 prologues[] = {
        0xf9400801, 0xa9c12408, 0xd101c3ff, 0xf9400800, 0xb000a8a8, 0xb000a8a8, 0xd10083ff,
        0xd101c3ff, 0xd10203ff, 0xf0009fc8, 0xf9400809, 0xa9ba7bfd, 0xf00252a8, 0xf9400800
    };
    for (u32 i = 0; i < sizeof executors / sizeof *executors; i++) {
        if (executors[i] < g_code_lo || executors[i] >= g_code_hi || gr32(executors[i]) != prologues[i]) {
            WARN("framerate: task executor hooks do not match this executable\n");
            return;
        }
    }
    int configured_hz = __atomic_load_n(&g_opt_fps, __ATOMIC_RELAXED);
    g_framerate.target = requested ? explicit_target ? (int)render_hz :
        inkypaint_frame_render_cap(configured_hz) : 0;
    __atomic_store_n(&g_framerate.simulating, 1, __ATOMIC_RELAXED);
    g_framerate.camera_enabled = g_settings.camera_interpolation;
    /* Bisection of the plaza's horizontal line, one part of the experiment left native each:
       frame_keep_alternation=1 keeps the framework's half-rate render alternation (+0x222) and vblank wait,
       frame_no_gate=1 runs the simulation on every frame (the game runs fast: for looking only),
       frame_no_gfx_hold=1 lets GameGfx's frame counter, its visual time and its effect phases advance on every frame */
    g_framerate.keep_alternation = g_settings.frame_alternation_kept;
    g_framerate.no_gate = g_settings.frame_gate_off;
    g_framerate.plaza60 = g_settings.plaza_at_60;
    g_framerate.no_gfx_hold = g_settings.frame_graphics_hold_off;
    g_framerate.effect_clock = g_settings.frame_effect_clock;
    {
        const char* allow = g_settings.frame_gate_allowed;
        if (allow && *allow && strlen(allow) + 3 < sizeof g_framerate.allow) {
            snprintf(g_framerate.allow, sizeof g_framerate.allow, ",%s,", allow);
            WARN("framerate: bisection: these gated jobs run on every frame: %s\n", allow);
        }
    }
    {
        const char* extra = g_settings.frame_gate_extra;
        if (extra && *extra && strlen(extra) + 3 < sizeof g_framerate.extra) {
            snprintf(g_framerate.extra, sizeof g_framerate.extra, ",%s,", extra);
            WARN("framerate: bisection: these jobs are gated too: %s\n", extra);
        }
        {
            unsigned hz = (unsigned)g_settings.logic_rate;
            if (hz >= 1 && hz < 60) {
                g_framerate.logic_hz = hz;
                WARN("framerate: test: the game's clock runs at %u steps a second (slow motion)\n", hz);
            }
        }
        if (g_settings.frame_step_limit > 0) {
            g_framerate.max_steps = (unsigned)g_settings.frame_step_limit;
            WARN("framerate: bisection: at most %u simulation steps a frame\n", g_framerate.max_steps);
        }
    }
    if (g_framerate.keep_alternation || g_framerate.no_gate || g_framerate.no_gfx_hold || !g_framerate.camera_enabled)
        WARN("framerate: bisection: alternation %s, gate %s, GameGfx hold %s, camera interpolation %s\n",
             g_framerate.keep_alternation ? "native" : "cleared", g_framerate.no_gate ? "off" : "on",
             g_framerate.no_gfx_hold ? "off" : "on", g_framerate.camera_enabled ? "on" : "off");
    g_framerate.trace = tracing;
    g_framerate.frame = hook(FRAME, frame);
    g_framerate.calc = hook(CALC, calc);
    if (requested) {
        if (gr32(INPUT_CALC) != 0xa9bc7bfd || gr32(INPUT_CALC + 0x40) != 0xd63f0100)
            fatal("Smooth motion: controller update hook does not match this executable");
        g_framerate.input_calc = hook(INPUT_CALC, input_calc);
        if (!g_framerate.input_calc) fatal("Could not install controller update hook");
        if (gr32(SCENE_RESET) != 0xa9bc7bfd)
            fatal("Smooth motion: scene frame hook does not match this executable");
        g_framerate.scene_reset = hook(SCENE_RESET, scene_reset);
        if (!g_framerate.scene_reset) fatal("Could not install scene frame hook");
        g_framerate.camera_view = hook(CAMERA_VIEW, camera_view);
        if (gr32(SCENE_CAMERA_VIEW) != 0x394b2008)
            fatal("Smooth motion: scene camera hook does not match this executable");
        g_framerate.scene_camera_view = hook(SCENE_CAMERA_VIEW, camera_view);
        if (!g_framerate.scene_camera_view) fatal("Could not install scene camera hook");
        if (gr32(RENDER_CAMERA_VIEW) != 0x6db92beb)
            fatal("Smooth motion: render camera hook does not match this executable");
        g_framerate.render_camera_view = hook(RENDER_CAMERA_VIEW, render_camera_view);
        if (!g_framerate.render_camera_view) fatal("Could not install render camera hook");
        g_framerate.game_gfx_calc = hook(GAME_GFX_CALC, game_gfx_calc);
        if (gr32(EFFECT_CALC) != 0xd102c3ff)
            fatal("Smooth motion: the effect clock hook does not match this executable");
        g_framerate.effect_calc = hook(EFFECT_CALC, effect_calc);
        if (!g_framerate.effect_calc) fatal("Could not install the effect clock hook");
        LOG("framerate: each effect module advances by the game time since its own last calculation\n");
        /* Native setup runs per render, but its mixed actor phase is split at
           the stateful leaves rather than repeating gameplay on extra frames. */
        g_framerate.actor_render = g_settings.actor_render;
        if (g_framerate.actor_render) {
            if (gr32(ACTOR_SCHEDULE) != 0xd10583ff || gr32(0xccdc630ull) != 0xd10203ff ||
                gr32(ACTOR_CALC2) != 0xd10183ff || gr32(ACTOR_AFTER_CALC2) != 0xd10143ff ||
                gr32(ACTOR_SPECIAL_CALC2) != 0xa9bc7bfd)
                fatal("Smooth motion: actor phase hooks do not match this executable");
            g_framerate.actor_schedule = hook(ACTOR_SCHEDULE, actor_schedule);
            g_framerate.actor_calc2 = hook(ACTOR_CALC2, actor_calc2);
            g_framerate.actor_after_calc2 = hook(ACTOR_AFTER_CALC2, actor_calc2);
            g_framerate.actor_special_calc2 = hook(ACTOR_SPECIAL_CALC2, actor_calc2);
            if (!g_framerate.actor_schedule || !g_framerate.actor_calc2 ||
                !g_framerate.actor_after_calc2 || !g_framerate.actor_special_calc2)
                fatal("Could not install the actor phase hooks");
            LOG("framerate: native actor frame setup, with stateful actor callbacks fixed at 60 Hz\n");
        }
        /* Off by default: with the models' world transform interpolated the player's hair trailed the head while moving
           (the hair is simulated from the step's pose, not the interpolated one), and frame_model_interp=0 fixed it
           every time it was tried. frame_model_interp=1 turns it on, characters then move smoothly at 120 */
        g_framerate.model_enabled = g_settings.model_interpolation;
        if (g_framerate.model_enabled) {
            if (gr32(MODEL_SET_MTX) != 0xd10183ff || gr32(MODEL_SET_MTX + 0x128) != 0x9711060f)
                fatal("frame_model_interp: the model hook does not match this executable");
            if (gr32(MODEL_CALC) != 0xd10103ff || gr32(MODEL_CALC + 0x104) != 0x97ffaef5)
                fatal("Smooth motion: the model preparation hook does not match this executable");
            if (tracing) {
                g_framerate.model_calc = hook(MODEL_CALC, model_calc);
                if (!g_framerate.model_calc) fatal("Could not install the model preparation diagnostic");
            }
            g_framerate.model_set_mtx = hook(MODEL_SET_MTX, model_set_mtx);
            if (!g_framerate.model_set_mtx) fatal("Could not install the model transform hook");
            LOG("framerate: native model transforms interpolated between fixed steps\n");
        }
        if (gr32(MODEL_READY) == 0xa9be7bfd) {
            g_framerate.model_ready = hook(MODEL_READY, model_ready);
            if (!g_framerate.model_ready) fatal("Could not install the model readiness hook");
        } else WARN("framerate: the model readiness hook does not match this executable\n");
        g_framerate.anim_enabled = g_settings.animation_advance;
        if (g_framerate.anim_enabled) {
            if (gr32(ANIM_ADVANCE) != 0x39411008 || gr32(ANIM_ADVANCE + 0x34) != 0x1e200828)
                fatal("frame_anim_advance: the animation hook does not match this executable");
            g_framerate.anim_advance = hook(ANIM_ADVANCE, anim_advance);
            if (!g_framerate.anim_advance) fatal("Could not install the animation advance hook");
            LOG("framerate: animations advance by the game time each frame shows\n");
        }
        if (gr32(PARTICLE_ANIM) != 0xd10303ff || gr32(PARTICLE_ANIM + 0x90) != 0xb94a9268)
            fatal("Smooth motion: the particle sequence hook does not match this executable");
        g_framerate.particle_anim = hook(PARTICLE_ANIM, particle_anim);
        if (!g_framerate.particle_anim) fatal("Could not install the particle sequence hook");
        LOG("framerate: a particle sequence advances one frame for each simulation step, 60 a second\n");
        if (UI2D_FRAME_ANIM < g_code_lo || UI2D_FRAME_ANIM >= g_code_hi || gr32(UI2D_FRAME_ANIM) != 0xd10343ff ||
            gr32(UI2D_FRAME_ANIM + 0x3c) != 0xb9457e68 || gr32(UI2D_FRAME_ANIM + 0x934) != 0xb9057e68)
            fatal("Smooth motion: the ui2d frame animation hook does not match this executable");
        g_framerate.ui2d_frame_anim = hook(UI2D_FRAME_ANIM, ui2d_frame_anim);
        if (!g_framerate.ui2d_frame_anim) fatal("Could not install the ui2d frame animation hook");
        LOG("framerate: a ui2d layout animation advances by the simulation steps, 60 a second\n");
        LOG("framerate: the jobs that run on every frame advance by that frame's real time\n");
    }
    for (u32 i = 0; i < sizeof executors / sizeof *executors; i++) {
        g_framerate.execute[i] = hook(executors[i], execute_job);
        if (!g_framerate.execute[i]) fatal("Could not install a frame task executor hook");
    }
    g_framerate.build_graph = hook(BUILD_GRAPH, build_graph);
    g_framerate.module_calc = hook(MODULE_CALC, module_calc);
    if (!g_framerate.frame || !g_framerate.calc || !g_framerate.build_graph || !g_framerate.module_calc ||
        (requested && (!g_framerate.camera_view || !g_framerate.game_gfx_calc)))
        fatal("Could not install task graph diagnostics");
    if (g_framerate.target)
        LOG("framerate: experimental %d Hz rendering, fixed 60 Hz simulation and render interpolation\n", g_framerate.target);
    else
        LOG("frame-graph: inspecting task descriptors without changing game timing\n");
}
