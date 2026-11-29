/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The raiders build's engine hooks. Its engine picks a pass's shader variant at draw time: the FilterAA
   pass reads a mode byte that selects the FXAA variant or the pass-through variant of the same program,
   and the game's own settings applier writes that byte too, so the wrapper writes it before every draw.
   Its scene parameters sit in 135 static records of .data.rel.ro (0xca43820 on, stride 0x80): the getter
   at the record's +0x40, the setter at +0x60, and every call goes through those slots indirectly. A setter
   takes the wrapper instance in x0, the scene in x1 and the value's address in x2, so a wrapper rewrites the
   value before the original runs and every apply and lerp of the scene lands on it, defaults included. */
#include "nx/runtime/inkypaint_graphics_raiders.h"
#include "nx/runtime/inkypaint_hooks.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"
#include "nx/memory/mem.h"
#include <string.h>

static EngineHook g_aa;
static u32 g_aa_logged;
static EngineHook g_rbloom, g_rdof, g_rshadow, g_rshadow_pp, g_rzfog, g_ryfog;
static EngineHook g_rflare_small, g_rflare_large, g_rshadow_map, g_rcascades, g_renvfx;
static EngineHook g_rapply;
/* The graphics settings apply (0xb50ac60). With a save's bytes matching its stored state it takes a fast path
   that never recomputes: it writes the present crop from the pair stored at +0x10, whatever that pair is. The
   constructor stores the docked 4K pair there at boot, so the apply alone would keep the 4K picture whatever the
   resolution table says. The wrapper below replaces a full-size pair at +0x10 with the picked one and sets the
   apply's own 'the picture changed' bit (+0x8, 0x200000): the apply then writes the crop, its params and its
   stored pair from the wrapper's value, the same way it writes its own. A pair the game itself computed smaller
   (its quality tiers) is left alone. */
static void present_size_apply(CPU* c, u64 entry) {
    static const u32 picked[4][2] = {{3840, 2160}, {1920, 1080}, {1280, 720}, {854, 480}};
    unsigned pick = (unsigned)g_settings.emulated_tv_resolution;
    u64 s = c->x[0];
    if (pick <= 3 && s) {
        u32 w = picked[pick][0], h = picked[pick][1], cw = gr32(s + 0x10), ch = gr32(s + 0x14);
        int full = (cw == 3840 && ch == 2160) || (cw == 1920 && ch == 1080);
        if (full && (cw != w || ch != h)) {
            gw32(s + 0x10, w);
            gw32(s + 0x14, h);
            gw32(s + 0x8, gr32(s + 0x8) | 0x200000u);
            LOG_LIMIT(2, "hooks: the game's picture is %ux%u\n", w, h);
        }
    }
    g_rapply.original(c, entry);
}
/* The build's resolution table in .rodata at 0xc181c04: seven (w, h) pairs, stride 8, the single source of the
   window sizes its graphics settings apply (0xb50ac60, the only reader) gives the present window: the apply caps
   its crop with the entry the active quality picks, and reads the same entries for its settings and its menu, so
   a rewritten entry sizes the whole picture and nothing sees a value the apply did not write. The loader maps
   .rodata read-only (loader.c), so the page lifts for the writes and drops back. */
static void present_size_patch(void) {
    static const u32 built[7][2] = {{640, 480},   {720, 480},  {1280, 720}, {1600, 900},
                                    {1920, 1080}, {2560, 1440}, {3840, 2160}};
    static const u32 picked[4][2] = {{3840, 2160}, {1920, 1080}, {1280, 720}, {854, 480}};
    unsigned pick = (unsigned)g_settings.emulated_tv_resolution;
    u64 table = 0xc181c04, page = table & ~0xfffull;
    if (pick > 3) return;
    for (unsigned i = 0; i < 7; i++)
        if (gr32(table + i * 8) != built[i][0] || gr32(table + i * 8 + 4) != built[i][1]) {
            WARN("hooks: the resolution table does not match this executable\n");
            return;
        }
    if (mem_set_state(page, 0x1000, MS_CODE, PERM_RW)) return;
    for (unsigned i = 0; i < 7; i++) {
        gw32(table + i * 8, picked[pick][0]);
        gw32(table + i * 8 + 4, picked[pick][1]);
    }
    if (mem_set_state(page, 0x1000, MS_CODE, PERM_R))
        WARN("hooks: the resolution table's page did not return to read-only\n");
    LOG("hooks: the game's picture is %ux%u\n", picked[pick][0], picked[pick][1]);
}
static void put_byte(u64 a, u8 v) {
    u64 w = a & ~3ull;
    u32 shift = (u32)((a & 3) * 8);
    gw32(w, (gr32(w) & ~(0xffu << shift)) | ((u32)v << shift));
}
/* FilterAA's holder draw at 0xb43d2a0 is reached through a dispatch slot, so it is hookable. It takes the
   holder in x0 and calls the pass draw 0xb443ec0 directly with the pass at holder+0x2e0. A direct call is
   compiled into its caller, so a hook at 0xb443ec0 never fires. The pass ctor 0xb43f340 installs the pass
   vtable 0xcc03fc0; 0xcc03f28 is the holder's vtable, which 0xb437c60 installs. Patch the mode byte at pass+0xa3b before
   the original calls the draw: it is the shader-slot index, 1 the FXAA variant, 0 the pass-through one. */
static void aa_draw(CPU* c, u64 entry) {
    u64 holder = c->x[0], pass = holder + 0x2e0;
    if (!g_settings.anti_aliasing && holder && gr64(pass) == 0xcc03fc0) {
        put_byte(pass + 0xa3b, 0);
        if (!(__atomic_fetch_or(&g_aa_logged, 1, __ATOMIC_RELAXED) & 1))
            LOG("graphics: anti-aliasing pass takes the plain variant\n");
    }
    g_aa.original(c, entry);
}
/* The Config group's three records hold the depth shadow, its post-processing and the occlusion culling
   enable, in that order by their +0x180 chains (+0x4e0, +0x600, +0x680): the one run that checks them is
   the first with those effects turned off. */
static void bloom_or_dof(CPU* c, u64 entry) {
    int off = entry == g_rbloom.address ? !g_settings.bloom : !g_settings.depth_of_field;
    inkypaint_env_set(c, entry, off, &g_rbloom, &g_rdof);
}
static void shadows_off(CPU* c, u64 entry) {
    inkypaint_env_set(c, entry, !g_settings.shadows, &g_rshadow, &g_rshadow_pp);
}
static void fog_off(CPU* c, u64 entry) {
    inkypaint_env_set(c, entry, !g_settings.fog, &g_rzfog, &g_ryfog);
}
static void flares_off(CPU* c, u64 entry) {
    inkypaint_env_set(c, entry, !g_settings.lens_flares, &g_rflare_small, &g_rflare_large);
}
static void envfx_off(CPU* c, u64 entry) {
    inkypaint_env_set(c, entry, !g_settings.environment_effects, &g_renvfx, NULL);
}
/* DynamicShadowMapSize: two u32s at the value's address, each rounded up to a multiple of 8 by the
   original and checked against 2048. */
static void shadow_map_set(CPU* c, u64 entry) {
    float scale = g_settings.shadow_map_scale;
    if (scale != 1 && c->x[2])
        for (unsigned i = 0; i < 2; i++) {
            u32 v = gr32(c->x[2] + i * 4);
            if (v) gw32(c->x[2] + i * 4, (u32)((float)v * scale));
        }
    g_rshadow_map.original(c, entry);
}
/* DynamicShadowCascadeNum: one u32, which the original clamps to the engine's own range. */
static void cascades_set(CPU* c, u64 entry) {
    u32 most = (u32)g_settings.shadow_cascades;
    if (most && c->x[2] && gr32(c->x[2]) > most) gw32(c->x[2], most);
    g_rcascades.original(c, entry);
}
void inkypaint_graphics_raiders_init(void) {
    if (inkypaint_any_title() || g_hle.kernel.title_id != INKYPAINT_RAIDERS_TITLE_ID) return;
    /* The addresses and words below are the product.100 build's. */
    present_size_patch();
    static const u32 apply_words[4] = {0xd503237f, 0xd10143ff, 0xa9017bfd, 0xa9025ff8};
    static const u32 aa_words[4] = {0xd503237f, 0xd10503ff, 0xa90e7bfd, 0xa90f6ffc};
    g_rapply.address = 0xb50ac60;
    memcpy(g_rapply.words, apply_words, sizeof apply_words);
    g_rapply.wrapper = present_size_apply;
    g_rapply.name = "present size apply";
    inkypaint_hook_install(&g_rapply);
    g_aa.address = 0xb43d2a0;
    memcpy(g_aa.words, aa_words, sizeof aa_words);
    g_aa.wrapper = aa_draw;
    g_aa.name = "anti-aliasing pass";
    inkypaint_hook_install(&g_aa);
    static const struct { u64 address; u32 words[4]; GuestFn wrapper; const char* name; } sites[] = {
        {0x91eeba0, {0xf94d2428, 0xb4000068, 0x39400049, 0x39202109}, bloom_or_dof, "bloom"},
        {0x91ef930, {0xf94d2c28, 0xb4000088, 0x39400049, 0x52821c0a}, bloom_or_dof, "depth of field"},
        {0x91ed730, {0xf940c028, 0xb4000068, 0x39400049, 0x39138109}, shadows_off, "depth shadows"},
        {0x91ed770, {0xf940c028, 0xb4000068, 0x39400049, 0x39180109}, shadows_off, "shadow post-processing"},
        {0x91ed8c0, {0xd503237f, 0xa9be7bfd, 0xf9000bf3, 0x910003fd}, fog_off, "depth fog"},
        {0x91ee060, {0xd503237f, 0xa9be7bfd, 0xf9000bf3, 0x910003fd}, fog_off, "height fog"},
        {0x91f1ae0, {0xd503237f, 0xa9be7bfd, 0xf9000bf3, 0x910003fd}, flares_off, "lens flares small"},
        {0x91f18e0, {0xd503237f, 0xa9be7bfd, 0xf9000bf3, 0x910003fd}, flares_off, "lens flares large"},
        {0x91f2190, {0xd503237f, 0xa9bd7bfd, 0xf9000bf5, 0xa9024ff4}, envfx_off, "environment effects"},
        {0x91ef3e0, {0xf946b028, 0xb4000268, 0xb9400049, 0x11001d29}, shadow_map_set, "shadow map size"},
        {0x91ef460, {0xf946b028, 0xb4000188, 0xb9400049, 0xb943890a}, cascades_set, "shadow cascades"}
    };
    /* A hook that does not match is said and not installed, so its wrapper never answers. Each wrapper
       selects its original by entry, so a skipped hook leaves no wrapper to call a null original */
    EngineHook* hook[] = {&g_rbloom,        &g_rdof,         &g_rshadow,     &g_rshadow_pp,
                          &g_rzfog,         &g_ryfog,        &g_rflare_small, &g_rflare_large,
                          &g_renvfx,        &g_rshadow_map,  &g_rcascades};
    for (unsigned i = 0; i < 11; i++) {
        hook[i]->address = sites[i].address;
        memcpy(hook[i]->words, sites[i].words, sizeof sites[i].words);
        hook[i]->wrapper = sites[i].wrapper;
        hook[i]->name = sites[i].name;
        inkypaint_hook_install(hook[i]);
    }
}
