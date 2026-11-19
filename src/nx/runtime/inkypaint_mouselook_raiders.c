/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The raiders build's player camera (native_mouse_camera): the mouse turns the camera directly, as the
   0100 build does. The wrapper's body is in inkypaint_mouselook_common.c.

   0xa47f220 is the player camera's main update (x0 the camera). Its head recomputes the per-pass gyro
   sample at camera+0x1608/+0x160c (0xa47f2cc) as the controller attitude's row (sensor+0x3f50
   +0x4/+0x10/+0x1c) dot the sensor's angular velocity at sensor+0x3f74, and the only reader of the
   sample (0xa4809fc) runs inside the same call, so a write to the sample is overwritten before the game
   reads it. The turn goes into the velocity instead, and the head's own dot carries it: +0x10/+0x1c
   hold the wrapper's sinf/cosf of the mouse's pitch, so v1 += yaw*sin and v2 += yaw*cos grow the sample
   by exactly yaw. After the call the wrapper takes its addition back out, so every other reader of the
   velocity sees the game's own value. The pitch the update takes from the controller's attitude matrix
   at [[camera+0x1828]+0x68]+0x3f50 (stored at camera+0x15c8, 0xa481410), which the wrapper sets to the
   pitch the mouse has turned to, so the game's limits still apply.

   The pitch the game RENDERS does not come from that field: it is an eye/interest height pair that a spline
   chases, and the chase's parameter is the sensor-side tilt at camera+0x178, copied each pass from the
   six-axis pipeline. With no motion data that pipeline holds its stale value, so at an engage the chase
   runs its angle (camera+0x15c0) to its up target of -75 and the camera looks at the sky, whatever the
   pitch field says. The wrapper holds the tilt at rest through the sentinel and once at engage, so the
   chase starts from its near-level default instead. The signs and the sample's unit keep the 0100
   calibration: one run confirms them. */
#include "nx/runtime/inkypaint_mouselook_raiders.h"
#include "nx/runtime/inkypaint_mouselook_common.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"
#include <math.h>
#include <string.h>

static EngineHook g_raiders_camera;

static void raiders_yaw_add(MouselookCam* m, uint64_t camera, uint64_t sensor, float yaw, float rad) {
    /* the update's head recomputes the sample from the velocity it projects with the attitude row:
       with +0x10/+0x1c at our sinf/cosf of the pitch, v1 += yaw*sin and v2 += yaw*cos make the head's
       dot carry exactly yaw */
    if (!sensor) return;
    m->inj_a = yaw * sinf(rad);
    m->inj_b = yaw * cosf(rad);
    inkypaint_write_f32(sensor + 0x3f78, inkypaint_read_f32(sensor + 0x3f78) + m->inj_a);
    inkypaint_write_f32(sensor + 0x3f7c, inkypaint_read_f32(sensor + 0x3f7c) + m->inj_b);
}

static void raiders_yaw_take_back(MouselookCam* m, uint64_t camera, uint64_t sensor) {
    /* the head has taken the turn out of the velocity inside the call; put the game's own value back */
    if (!sensor || (m->inj_a == 0.0f && m->inj_b == 0.0f)) return;
    inkypaint_write_f32(sensor + 0x3f78, inkypaint_read_f32(sensor + 0x3f78) - m->inj_a);
    inkypaint_write_f32(sensor + 0x3f7c, inkypaint_read_f32(sensor + 0x3f7c) - m->inj_b);
}

static MouselookCam g_cam = {
    .pitch_off = 0x15c8,
    .sensor_off = 0x1828,
    .sensor_link = 0x68,
    .view_off = 0x198,
    .hold_off = 0x178,
    .angle_off = 0x15c0,
    .yaw_add = raiders_yaw_add,
    .yaw_take_back = raiders_yaw_take_back,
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
