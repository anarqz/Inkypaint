/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* Splatoon 3 11.3.0: the mouse turns the player's camera directly (native_mouse_camera), instead of through the
   controller's motion sensor (kbm.c, which feeds no gyro while this is on). The wrapper's body is in
   inkypaint_mouselook_common.c.

   0xa8fbe20 is the player camera's main update (x0 the PlayerCamera). Its gyro path: a per-pass sample lands
   at camera+0x166c/+0x1670 (0xa8f5530), written by an earlier pass and only read by the update, which feeds
   it through an input filter into the direction the view error-chases, and the chase turns 0.15 of the
   error a pass (0xa8ff3fc to 0xa8ff4c0) while camera+0x1770 only tracks what it has not applied yet. That
   filter is per pass and nonlinear, so a turn that arrives after skipped updates did not add up.

   The wrapper turns the view vector at camera+0x18c/+0x190/+0x194 itself, after the update, by the mouse's
   turn. The game's own rotation blocks also turn this vector, and the wrapper's turn is applied last, so the
   movement is one to one with the mouse and has no per-pass smoothing. The per-pass sample at camera+0x166c is
   not written.

   The pitch the update takes from the controller's attitude matrix at [[camera+0x1970]+0x60]+0x3f50 (stored
   at camera+0x162c, 0xa8fe2c8), which the wrapper sets to the pitch the mouse has turned to, so the game's
   limits still apply. */
#include "nx/runtime/inkypaint_mouselook.h"
#include "nx/runtime/inkypaint_mouselook_common.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"
#include <string.h>

static EngineHook g_camera;

/* The camera stops looking up before 80: with that as the end, the mouse went past where the view stopped
   and had to come back the difference before it looked down again. 60 removed it in play (mouselook_up
   sets it) */
static MouselookCam g_cam = {
    .pitch_off = 0x162c,
    .sensor_off = 0x1970,
    .sensor_link = 0x60,
    .view_off = 0x18c,
    .limit_up = 60.0f,
    .limit_down = -PITCH_LIMIT,
    .trace = -1,
};

static void camera_update(CPU* c, uint64_t entry) {
    inkypaint_mouselook_update(c, entry, &g_cam, &g_camera);
}

void inkypaint_mouselook_init(void) {
    /* The setting is not read yet here (the keyboard and mouse table is applied after startup), so the hook goes in
       on this executable and kbm_look_take is asked each frame: off, the wrapper only runs the original */
    if (inkypaint_any_title() || g_hle.kernel.title_id != INKYPAINT_TITLE_ID) return;
    g_camera.address = 0xa8fbe20;
    memcpy(g_camera.words, ((const uint32_t[4]){0xd104c3ff, 0x6d093bef, 0x6d0a33ed, 0x6d0b2beb}), 16);
    g_camera.wrapper = camera_update;
    g_camera.name = "camera";
    if (!inkypaint_hook_install(&g_camera)) return;
    inkypaint_mouselook_limits(&g_cam);
    LOG("mouselook: camera hook ready, used while native_mouse_camera is on\n");
}
