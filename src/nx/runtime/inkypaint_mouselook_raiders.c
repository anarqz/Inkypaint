/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The raiders build's player camera (native_mouse_camera): the mouse turns the camera directly, as the
   0100 build's inkypaint_mouselook.c does, through the same engine paths at this executable's addresses.

   0xa47f220 is the player camera's main update (x0 the camera). Its gyro path: a per-pass sample lands at
   camera+0x1608/+0x160c (0xa47f2cc), the update feeds it through the input filter into the direction the view
   error-chases, and the chase turns its share a pass while camera+0x162c only tracks what it has not applied
   yet. The wrapper adds the mouse's counts to the sample as a turn, never a rate: each count converts once,
   so the turn is independent of how often the update runs. The pitch it takes from the controller's attitude
   matrix at [[camera+0x1828]+0x68]+0x3f50 (atan2 of +0x10 and +0x1c, stored at camera+0x15c8, 0xa481410), which
   the wrapper sets to the pitch the mouse has turned to, so the game's limits still apply. The signs and the
   sample's unit keep the 0100 calibration: one run confirms them. */
#include "nx/runtime/inkypaint_mouselook_raiders.h"
#include "nx/runtime/inkypaint_hooks.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/kbm.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"
#include "nx/memory/mem.h"
#include <math.h>
#include <string.h>

#define BASE_DEG           0.06f /* degrees per count at 100%, as kbm.c's motion aim */
#define PI_F               3.14159265358979f
#define YAW_SAMPLE_PER_DEG 0.00637f /* the 0100 calibration's feel: one run confirms this game's unit */
#define YAW_SIGN           (-1.0f)
#define PITCH_SIGN         (1.0f)
#define PITCH_GAIN         0.85f
#define PITCH_LIMIT        80.0f /* mouselook_up and mouselook_down set the two ends, in degrees */
#define SENTINEL_PITCH     -90.0f /* what the camera holds as its pitch while it ignores the attitude */

static EngineHook g_raiders_camera;
static float pitch_deg;
static int ignored;
static float limit_up = 60.0f, limit_down = -PITCH_LIMIT;

static float read_float(u64 a) {
    u32 bits = gr32(a);
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}
static void write_float(u64 a, float f) {
    u32 bits;
    memcpy(&bits, &f, sizeof bits);
    gw32(a, bits);
}
static void camera_update(CPU* c, u64 entry) {
    u64 camera = c->x[0], sensor;
    float dx, dy, rad;
    if (kbm_look_take(&dx, &dy) && camera) {
        float scale = BASE_DEG * (float)g_settings.camera_sensitivity / 100.0f;
        float sy = (float)g_settings.camera_vertical_sensitivity / 100.0f;
        pitch_deg -= PITCH_GAIN * PITCH_SIGN * dy * scale * sy * (g_settings.mouse_invert_vertical ? -1.0f : 1.0f);
        pitch_deg = fminf(fmaxf(pitch_deg, limit_down), limit_up);
        /* while the camera ignores the attitude (a screen being entered), the mouse's pitch starts again from
           level, as a controller held at rest does */
        if (ignored) pitch_deg = 0;
        if (dx != 0) {
            float yaw = YAW_SIGN * dx * scale * YAW_SAMPLE_PER_DEG;
            write_float(camera + 0x1608, read_float(camera + 0x1608) + yaw);
            write_float(camera + 0x160c, read_float(camera + 0x160c) + yaw);
        }
        sensor = gr64(camera + 0x1828);
        if (sensor) sensor = gr64(sensor + 0x68);
        if (sensor) {
            /* pitch = -57.29578 * atan2 of the matrix's +0x10 and +0x1c entries: set them to the mouse's pitch */
            rad = -pitch_deg * PI_F / 180.0f;
            write_float(sensor + 0x3f50 + 0x10, sinf(rad));
            write_float(sensor + 0x3f50 + 0x1c, cosf(rad));
        }
    }
    g_raiders_camera.original(c, entry);
    ignored = camera && fabsf(read_float(camera + 0x15c8) - SENTINEL_PITCH) < 0.01f &&
              fabsf(pitch_deg - SENTINEL_PITCH) > 1.0f;
    /* mouselook_trace=1: the pitch we set and what the camera holds after its update */
    {
        static int trace = -1;
        static unsigned n;
        if (trace < 0) trace = g_settings.mouselook_trace;
        if (trace && camera && ++n % 20 == 0)
            LOG("mouselook: ours %.1f | 15c8 %.1f | view %.3f %.3f %.3f\n", pitch_deg,
                read_float(camera + 0x15c8), read_float(camera + 0x198), read_float(camera + 0x19c),
                read_float(camera + 0x1a0));
    }
}
void inkypaint_mouselook_raiders_init(void) {
    if (inkypaint_any_title() || g_hle.kernel.title_id != INKYPAINT_RAIDERS_TITLE_ID) return;
    /* The addresses and words below are the product.100 build's. */
    g_raiders_camera.address = 0xa47f220;
    memcpy(g_raiders_camera.words, ((const u32[4]){0xd503237f, 0xd10603ff, 0x6d0e3bef, 0x6d0f33ed}), 16);
    g_raiders_camera.wrapper = camera_update;
    g_raiders_camera.name = "raiders camera";
    if (!inkypaint_hook_install(&g_raiders_camera)) return;
    if (g_settings.mouselook_limit_up != 0) limit_up = fminf(fmaxf(g_settings.mouselook_limit_up, 1.0f), PITCH_LIMIT);
    if (g_settings.mouselook_limit_down != 0)
        limit_down = fminf(fmaxf(g_settings.mouselook_limit_down, -PITCH_LIMIT), -1.0f);
    LOG("mouselook: raiders camera hook ready, used while native_mouse_camera is on\n");
}
