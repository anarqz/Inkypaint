/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The raiders build's player camera (native_mouse_camera): the mouse turns the camera directly, as the
   0100 build does. The wrapper's body is in inkypaint_mouselook_common.c.

   0xa47f220 is the player camera's main update (x0 the camera). Its view vector is camera+0x198 (x), +0x19c
   (y) and +0x1a0 (z), and the update turns it each pass from its yaw input at camera+0x1608. The wrapper
   turns that view vector itself after the update, by the mouse's whole turn, so the movement is one to one
   and no per-pass smoothing shapes it. The pitch the update takes from the controller's attitude matrix at
   [[camera+0x1828]+0x68]+0x3f50 (stored at camera+0x15c8, 0xa481410), which the wrapper sets to the pitch the
   mouse has turned to, so the game's limits still apply.

   The pitch the game RENDERS does not come from that field: it is an eye/interest height pair that a spline
   chases, and the chase's parameter is the sensor-side tilt at camera+0x178, copied each pass from the
   six-axis pipeline. With no motion data that pipeline holds its stale value, so at an engage the chase
   runs its angle (camera+0x15c0) to its up target of -75 and the camera looks at the sky, whatever the
   pitch field says. The wrapper holds the tilt at rest through the sentinel and once at engage, so the
   chase starts from its near-level default instead. */
#include "nx/runtime/inkypaint_mouselook_raiders.h"
#include "nx/runtime/inkypaint_mouselook_common.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"
#include <string.h>

static EngineHook g_raiders_camera;

static MouselookCam g_cam = {
    .pitch_off = 0x15c8,
    .sensor_off = 0x1828,
    .sensor_link = 0x68,
    .view_off = 0x198,
    .hold_off = 0x178,
    .angle_off = 0x15c0,
    .limit_up = 60.0f,
    .limit_down = -PITCH_LIMIT,
    .trace = -1,
};

static void camera_update(CPU* c, uint64_t entry) {
    inkypaint_mouselook_update(c, entry, &g_cam, &g_raiders_camera);
}

void inkypaint_mouselook_raiders_init(void) {
    if (inkypaint_any_title() || g_hle.kernel.title_id != INKYPAINT_RAIDERS_TITLE_ID) return;
    /* The addresses and words below are the product.100 build's. */
    g_raiders_camera.address = 0xa47f220;
    memcpy(g_raiders_camera.words, ((const uint32_t[4]){0xd503237f, 0xd10603ff, 0x6d0e3bef, 0x6d0f33ed}), 16);
    g_raiders_camera.wrapper = camera_update;
    g_raiders_camera.name = "raiders camera";
    if (!inkypaint_hook_install(&g_raiders_camera)) return;
    inkypaint_mouselook_limits(&g_cam);
    LOG("mouselook: raiders camera hook ready, used while native_mouse_camera is on\n");
}
