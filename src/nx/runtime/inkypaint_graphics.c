/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* 11.3.0: gsys's resolution update publishes the primary scene's viewport scale before render-buffer preparation.
   Its native parameter bindings control optional post-processing. Irradiance CPU reads land GPU results.
   GPU data textures and simulation stay native. */
#include "nx/runtime/inkypaint_graphics.h"
#include "nx/runtime/inkypaint_bounds.h"
#include "nx/runtime/inkypaint_hooks.h"
#include "nx/runtime/inkypaint_graphics_policy.h"
#include "nx/runtime/inkypaint_heapscale.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/guest_jit.h"
#include "nx/runtime/loader.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"
#include "nx/memory/mem.h"
#include "nx/gpu/renderer.h"
#include <math.h>
#include <string.h>

static struct {
    EngineHook hook[8];
    u64 gpu_sum, gpu_max;
    u32 gpu_samples;
    int enabled;
    float scale;
    InkypaintResolutionPolicy policy;
    char pad[64]; /* GPU timing writes scale/policy, game render preparation writes logged */
    u32 logged;
} g_graphics;
static EngineHook g_bounds, g_irradiance, g_lod, g_aa;
static EngineHook g_flares_small, g_flares_large, g_shadow_map, g_shadow_cascades, g_envfx;

int inkypaint_graphics_engine_scale(void) { return g_graphics.enabled; }
void inkypaint_graphics_gpu_time(uint64_t ns) {
    if (!g_graphics.enabled || ns < 100000 || ns > 500000000) return;
    g_graphics.gpu_sum += ns;
    if (ns > g_graphics.gpu_max) g_graphics.gpu_max = ns;
    if (++g_graphics.gpu_samples == 300) {
        LOG("graphics: completed GPU work %.2f ms average, %.2f ms peak over 300 samples\n",
            g_graphics.gpu_sum / 300e6, g_graphics.gpu_max / 1e6);
        g_graphics.gpu_sum = g_graphics.gpu_max = g_graphics.gpu_samples = 0;
    }
    float scale;
    __atomic_load(&g_graphics.scale, &scale, __ATOMIC_RELAXED);
    if (!g_settings.dynamic_resolution) return;
    float next = inkypaint_resolution_sample(&g_graphics.policy, ns, scale, g_settings.minimum_render_scale,
                                             inkypaint_heapscale_clamp(g_settings.resolution_scale),
                                             g_settings.dynamic_resolution_target);
    if (next != scale) {
        __atomic_store(&g_graphics.scale, &next, __ATOMIC_RELAXED);
        LOG("graphics: dynamic render scale %.3fx (GPU %.2f ms, target %d FPS)\n", next,
            g_graphics.policy.filtered_ns / 1e6, g_settings.dynamic_resolution_target);
    }
}
static void quality(CPU* c, u64 entry) {
    unsigned i;
    for (i = 0; i < 8 && g_graphics.hook[i].address != entry; i++) {}
    if (i == 8) return;
    if (!i) {
        g_graphics.hook[0].original(c, entry);
        float scale;
        __atomic_load(&g_graphics.scale, &scale, __ATOMIC_RELAXED);
        if (scale == 1 && g_settings.bloom && g_settings.depth_of_field && g_settings.shadows &&
            g_settings.vignette && g_settings.fog) return;
        /* The same live singleton chain read by the original at 0x936acf0. No scene object is retained. */
        u64 slot = gr64(0xdf25258), system = slot ? gr64(slot) : 0;
        u64 holder = system ? gr64(system + 0x48) : 0, scene = holder ? gr64(holder) : 0;
        u64 buffers = scene ? gr64(scene + 0x3088) : 0;
        u64 context = buffers && gr32(buffers + 8) ? gr64(buffers + 0x10) : 0;
        if (!context) return;
        float x = inkypaint_read_f32(context + 0x22b0), y = inkypaint_read_f32(context + 0x22b4);
        if (scale != 1 && isfinite(x) && isfinite(y) && x > 0 && y > 0 && x <= 1 && y <= 1) {
            inkypaint_write_f32(context + 0x22b0, x * scale);
            inkypaint_write_f32(context + 0x22b4, y * scale);
            if (!(__atomic_fetch_or(&g_graphics.logged, 1, __ATOMIC_RELAXED) & 1))
                LOG("graphics: primary scene viewport scaled %.3fx (native %.3f x %.3f)\n", scale, x, y);
        }
        /* Defaults often bypass the parameter manager's setters. Apply disabled effects here too, through those
           very bindings, once the original has resolved the live scene. Never retain its pointers across frames. */
        for (unsigned effect = 1; effect < 8; effect++) {
            int off = effect == 1 ? !g_settings.bloom : effect == 2 ? !g_settings.depth_of_field :
                      effect < 5 ? !g_settings.shadows : effect == 5 ? !g_settings.vignette : !g_settings.fog;
            if (!off) continue;
            if (!g_graphics.hook[effect].original) continue;
            CPU call = *c;
            call.x[31] -= 16;
            call.x[1] = scene;
            call.x[2] = call.x[31];
            gw32(call.x[2], 0);
            g_graphics.hook[effect].original(&call, g_graphics.hook[effect].address);
            if (!(__atomic_fetch_or(&g_graphics.logged, 1u << effect, __ATOMIC_RELAXED) & (1u << effect)))
                LOG("graphics: engine %s disabled\n", g_graphics.hook[effect].name);
        }
        return;
    }
    int off = i == 1 ? !__atomic_load_n(&g_settings.bloom, __ATOMIC_RELAXED) :
              i == 2 ? !__atomic_load_n(&g_settings.depth_of_field, __ATOMIC_RELAXED) :
              i < 5 ? !__atomic_load_n(&g_settings.shadows, __ATOMIC_RELAXED) :
              i == 5 ? !__atomic_load_n(&g_settings.vignette, __ATOMIC_RELAXED) :
                       !__atomic_load_n(&g_settings.fog, __ATOMIC_RELAXED);
    if (!off) { g_graphics.hook[i].original(c, entry); return; }
    u64 sp = c->x[31];
    c->x[31] -= 16;
    c->x[2] = c->x[31];
    gw32(c->x[2], 0);
    if (!(__atomic_fetch_or(&g_graphics.logged, 1u << i, __ATOMIC_RELAXED) & (1u << i)))
        LOG("graphics: engine %s disabled\n", g_graphics.hook[i].name);
    g_graphics.hook[i].original(c, entry);
    c->x[31] = sp;
}
/* IrradianceSHTexture::read reads one texel directly from the CPU mapping after
   the game's fence. Render targets live in host images, so land their latest
   pixels before the original routine decodes FP16/FP32 and packs the light UBO.
   This runs when the game updates irradiance, not for every material draw. */
static void irradiance_read(CPU* c, u64 entry) {
    u32 index = (u32)c->x[2];
    u64 texture = c->x[0] + 8 + (index < 7 ? (u64)index * 0xb0 : 0);
    u32 format = gr32(texture + 0xa8) & 0xffff;
    if ((format == 0x2b || format == 0x2e) && g_renderer && g_renderer->rt_cpu_read) {
        u64 pool = gr64(texture + 0x10);
        u64 impl = pool ? gr64(pool + 0x18) : 0;
        u64 base = impl ? gr64(impl + 0x100) : 0;
        if (base) g_renderer->rt_cpu_read(base + gr32(texture), format == 0x2b ? 8 : 16);
    }
    g_irradiance.original(c, entry);
}
/* MatrixClipper's indirect callback transforms a model AABB. Read the matrix and
   bounds before writing: the caller may overlap input/output. The original builds
   eight stack corners and indexes them through six cached selectors; a scene
   transition with invalid selectors can address far outside that stack. */
static void bounds_transform(CPU* c, u64 entry) {
    (void)entry;
    float matrix[12], box[6], out[6];
    int32_t cached[6];
    for (unsigned i = 0; i < 12; i++) matrix[i] = inkypaint_read_f32(c->x[0] + 0x150 + i * 4);
    for (unsigned i = 0; i < 6; i++) {
        box[i] = inkypaint_read_f32(c->x[2] + i * 4);
        cached[i] = (int32_t)gr32(c->x[0] + 0x130 + (i < 3 ? i * 4 : 0x10 + (i - 3) * 4));
    }
    unsigned repaired = inkypaint_bounds_transform(out, box, matrix, cached);
    if (repaired)
        LOG_LIMIT(8, "graphics: rebuilt %u invalid matrix-clipper corner selectors at %llx\n", repaired,
                  (unsigned long long)c->x[0]);
    for (unsigned i = 0; i < 6; i++) inkypaint_write_f32(c->x[1] + i * 4, out[i]);
    c->pc = c->x[30];
}
/* LODThreshold's byml apply writes the two distances at which a model takes its next lower detail:
   End +0x30 and Start +0x34, the defaults 50 and 20. A model-detail scale under 1 shortens them after the
   apply, so the far detail loads earlier. The apply passes the live object in x0 and the reader in x1. */
static void lod_apply(CPU* c, u64 entry) {
    u64 obj = c->x[0];
    g_lod.original(c, entry);
    float scale = g_settings.model_detail;
    if (scale == 1 || !obj) return;
    float end = inkypaint_read_f32(obj + 0x30), start = inkypaint_read_f32(obj + 0x34);
    if (!isfinite(end) || !isfinite(start) || end <= 0 || start <= 0) return;
    inkypaint_write_f32(obj + 0x30, end * scale);
    inkypaint_write_f32(obj + 0x34, start * scale);
    if (!(__atomic_fetch_or(&g_graphics.logged, 0x100, __ATOMIC_RELAXED) & 0x100))
        LOG("graphics: model detail distances scaled %.2fx (native %.1f and %.1f)\n", scale, end, start);
}
/* game::gfx::AAType's value-to-string, one of the four functions of its reflection descriptor (0xdecb7a0),
   bound to the settings item at 0xe1dd318 alone. The pipeline resolver matches the returned string, "None",
   "FXAA" or "SMAA", against the FXAA_TYPE define table, so an index of 0 turns the anti-aliasing pass into
   its plain variant. */
static void aa_to_string(CPU* c, u64 entry) {
    if (!g_settings.anti_aliasing) c->x[1] = 0;
    g_aa.original(c, entry);
}
/* The environment setters are vtable thunks that every apply and lerp of the scene's parameters calls
   indirectly (the shared apply and lerp functions load the setter from the record's +0x60 slot), so a wrapper
   on a thunk sees each value the game applies, defaults included. Each takes the scene in x1 and the value's
   address in x2. The two lens-flare records share one wrapper: entry tells them apart. */
static void flares_set(CPU* c, u64 entry) {
    inkypaint_env_set(c, entry, !g_settings.lens_flares, &g_flares_small, &g_flares_large);
}
/* DynamicShadowMapSize: two int32s at the value's address, width and height, which the original rounds up to
   a multiple of 8. */
static void shadow_map_set(CPU* c, u64 entry) {
    float scale = g_settings.shadow_map_scale;
    if (scale != 1 && c->x[2])
        for (unsigned i = 0; i < 2; i++) {
            u32 v = gr32(c->x[2] + i * 4);
            if (v) gw32(c->x[2] + i * 4, (u32)((float)v * scale));
        }
    g_shadow_map.original(c, entry);
}
/* DynamicShadowCascadeNum: one int32, which the original clamps to the engine's own maximum. */
static void cascades_set(CPU* c, u64 entry) {
    u32 most = (u32)g_settings.shadow_cascades;
    if (most && c->x[2] && gr32(c->x[2]) > most) gw32(c->x[2], most);
    g_shadow_cascades.original(c, entry);
}
/* FieldEnvEffectEnable: one byte. The holder lives at a global ([[0xe058360]]), so the setter reads no scene. */
static void envfx_set(CPU* c, u64 entry) {
    inkypaint_env_set(c, entry, !g_settings.environment_effects, &g_envfx, NULL);
}
void inkypaint_graphics_init(void) {
    if (inkypaint_any_title() || g_hle.kernel.title_id != INKYPAINT_TITLE_ID) return;
    /* The addresses and words below are the 11.3.0 build's. */
    static const struct { u64 address; u32 words[4]; GuestFn wrapper; const char* name; } singles[] = {
        {0xc77b184, {0xd10183ff, 0xb981300a, 0x52800188, 0x910003e9}, bounds_transform,
         "matrix-clipper bounds"},
        {0x926bc94, {0x91002008, 0x52801609, 0x9ba92049, 0x71001c5f}, irradiance_read,
         "irradiance CPU readback"},
        {0x942d7c4, {0xd10243ff, 0xa9057bfd, 0xf90033f7, 0xa90757f6}, lod_apply, "model detail"},
        {0xc4bc62c, {0x7100083f, 0x54000148, 0xa9be7bfd, 0xf9000bf3}, aa_to_string, "anti-aliasing type"},
        {0x92887d4, {0xa9be7bfd, 0xa9014ff4, 0x910003fd, 0xf00264e9}, flares_set, "lens flares small"},
        {0x9288600, {0xa9be7bfd, 0xa9014ff4, 0x910003fd, 0xf00264e9}, flares_set, "lens flares large"},
        {0x9286880, {0xf949c828, 0xb4000268, 0xb9400049, 0x11001d29}, shadow_map_set, "shadow map size"},
        {0x92868e8, {0xf949c828, 0xb4000188, 0xb9400049, 0xb943710a}, cascades_set, "shadow cascades"},
        {0x928927c, {0xa9bc7bfd, 0xf9000bf7, 0xa90257f6, 0xa9034ff4}, envfx_set, "environment effects"}
    };
    EngineHook* single[] = {&g_bounds, &g_irradiance, &g_lod, &g_aa,
                            &g_flares_small, &g_flares_large, &g_shadow_map, &g_shadow_cascades, &g_envfx};
    for (unsigned i = 0; i < 9; i++) {
        single[i]->address = singles[i].address;
        memcpy(single[i]->words, singles[i].words, sizeof singles[i].words);
        single[i]->wrapper = singles[i].wrapper;
        single[i]->name = singles[i].name;
        inkypaint_hook_install(single[i]);
    }
    static const struct { u64 address; u32 words[4]; const char* name; } sites[] = {
        {0x936ab30, {0xd10103ff, 0xa9027bfd, 0xa9034ff4, 0x910083fd}, "resolution update"},
        {0x9286210, {0xf9556028, 0xb4000068, 0x39400049, 0x391f6109}, "bloom"},
        {0x9286d7c, {0xf9556828, 0xb4000088, 0x39400049, 0x52826a0a}, "depth of field"},
        {0x9285d08, {0xf940e028, 0xb4000068, 0x39400049, 0x39134109}, "depth shadows"},
        {0x9285d30, {0xf940e028, 0xb4000068, 0x39400049, 0x3917c109}, "shadow post-processing"},
        {0x9286fe0, {0xf9556828, 0xb40000a8, 0x39400049, 0x3943210a}, "vignette"},
        {0x9285e80, {0x90026ea8, 0x912c4108, 0xf9400100, 0xb4000060}, "depth fog"},
        {0x9286100, {0xf0026e88, 0x912c4108, 0xf9400100, 0xb4000060}, "height fog"}
    };
    for (unsigned i = 0; i < 8; i++)
        if (sites[i].address < g_code_lo || sites[i].address >= g_code_hi || g_code_hi - sites[i].address < 16 ||
            gr32(sites[i].address) != sites[i].words[0] || gr32(sites[i].address + 4) != sites[i].words[1] ||
            gr32(sites[i].address + 8) != sites[i].words[2] || gr32(sites[i].address + 12) != sites[i].words[3]) {
            WARN("graphics: quality hook %s does not match this executable\n", sites[i].name);
            return;
        }
    for (unsigned i = 0; i < 8; i++) {
        g_graphics.hook[i].address = sites[i].address;
        memcpy(g_graphics.hook[i].words, sites[i].words, sizeof sites[i].words);
        g_graphics.hook[i].wrapper = quality;
        g_graphics.hook[i].name = sites[i].name;
        if (!inkypaint_hook_install(&g_graphics.hook[i])) return;
    }
    g_graphics.scale = inkypaint_heapscale_clamp(g_settings.resolution_scale);
    g_graphics.enabled = 1;
    LOG("graphics: engine quality hooks ready, render scale %.3fx%s\n", g_graphics.scale,
        g_settings.dynamic_resolution ? " (dynamic)" : "");
}
