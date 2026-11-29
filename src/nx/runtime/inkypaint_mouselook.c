/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The one camera init both games use. A game supplies its data in its own file; this file picks the entry
   for the running title, installs its hook, and gives the wrapper its table. */
#include "nx/runtime/inkypaint_mouselook.h"
#include "nx/runtime/inkypaint_mouselook_common.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"

static MouselookGame* g_game;

static void camera_update(CPU* c, uint64_t entry) {
    inkypaint_mouselook_update(c, entry, &g_game->camera, &g_game->hook);
}

void inkypaint_mouselook_init(void) {
    MouselookGame* games[] = {&g_mouselook_0100, &g_mouselook_0400};
    unsigned i;
    /* the setting is not read yet here, so the hook goes in on any supported title and kbm_look_take is
       asked each frame: off, the wrapper only runs the original */
    if (inkypaint_any_title()) return;
    for (i = 0; i < sizeof games / sizeof games[0]; i++) {
        MouselookGame* game = games[i];
        if (g_hle.kernel.title_id != game->title_id) continue;
        game->hook.wrapper = camera_update;
        game->hook.name = game->name;
        if (!inkypaint_hook_install(&game->hook)) return;
        g_game = game;
        inkypaint_mouselook_limits(&game->camera);
        LOG("mouselook: %s hook ready, used while native_mouse_camera is on\n", game->name);
        return;
    }
}
