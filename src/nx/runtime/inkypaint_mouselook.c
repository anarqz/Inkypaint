/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* Splatoon 3 11.3.0: the mouse turns the player's camera directly (native_mouse_camera), instead of through the
   controller's motion sensor (kbm.c, which feeds no gyro while this is on).

   0xa8fbe20 is the player camera's main update (x0 the PlayerCamera). Its gyro path: a per-pass sample lands at
   camera+0x166c/+0x1670 (0xa8f5530), the update feeds it through an input filter into the direction the view
   error-chases, and the chase turns 0.15 of the error a pass (0xa8ff3fc to 0xa8ff4c0) while camera+0x1770 only
   tracks what it has not applied yet. The wrapper adds the mouse's counts to the sample, so no rate and no dt:
   the turn is independent of how often the update runs. The pitch it takes from the controller's attitude matrix
   at [[camera+0x1970]+0x60]+0x3f50 (stored at camera+0x162c, 0xa8fe2c8), which the wrapper sets to the pitch the
   mouse has turned to, so the game's limits still apply. */
#include "nx/runtime/inkypaint_mouselook.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/loader.h"
#include "nx/runtime/guest_jit.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/kbm.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"
#include "nx/hle/kernel/kernel.h"
#include "nx/memory/mem.h"
#include <math.h>
#include <string.h>

#define CAMERA_UPDATE 0xa8fbe20ull
#define CAMERA_WORD   0xd104c3ffu /* sub sp, sp, #0x130 */
#define BASE_DEG      0.06f       /* degrees per count at 100%, as kbm.c's motion aim */
#define PI_F          3.14159265358979f
/* The update takes the stored gyro sample at camera+0x166c/+0x1670 as a per-pass turn and feeds it through an
   input filter (poles 0.8 and 0.97) into the direction its view error-chases (the chase turns 0.15 of the error a
   pass, through the stick curve, 0xa8ff3fc to 0xa8ff4c0). The sample is never a rate: the update multiplies by no
   dt, so the mouse's counts go in as a turn too, each count converted once. The turn is then independent of how
   often the update runs: a pass that sees half the counts turns by half. camera+0x1770 only tracks what the chase
   has not applied (acc += raw - applied, drained by the turn each pass) and nothing rotates from it, so the
   sample is the one place a hook can turn the camera without the chase winding it back. The unit keeps the old
   60 fps calibration's feel. */
#define YAW_SAMPLE_PER_DEG 0.00637f
#define YAW_SIGN         (-1.0f)
#define PITCH_SIGN       (1.0f)
#define PITCH_LIMIT        80.0f /* mouselook_up and mouselook_down set the two ends, in degrees */
#define SENTINEL_PITCH     -90.0f /* what the camera holds as its pitch while it ignores the attitude (a screen being entered) */
/* The pitch is the user's feel, vertical felt larger than horizontal. */
#define PITCH_GAIN 0.85f

static GuestFn camera_original;
static float pitch_deg;
static int ignored; /* the camera held its sentinel pitch at its last update, so it was not reading our attitude */
/* The camera stops looking up before 80: with that as the end, the mouse went past where the view stopped and had to come
   back the difference before it looked down again. 60 removed it in play (mouselook_up sets it) */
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
    u64 camera = c->x[0], pad;
    float dx, dy, rad;
    if (kbm_look_take(&dx, &dy) && camera) {
        float scale = BASE_DEG * (float)g_settings.camera_sensitivity / 100.0f;
        float sy = (float)g_settings.camera_vertical_sensitivity / 100.0f;
        pitch_deg -= PITCH_GAIN * PITCH_SIGN * dy * scale * sy * (g_settings.mouse_invert_vertical ? -1.0f : 1.0f);
        pitch_deg = fminf(fmaxf(pitch_deg, limit_down), limit_up);
        /* While the camera ignores the attitude (a screen being entered, it holds -90 as its pitch), the mouse's pitch
           starts again from level, as a controller held at rest does: otherwise the stale pitch of the last screen is
           what the camera jumps to when it takes the attitude again */
        if (ignored) pitch_deg = 0;
        if (dx != 0) {
            float yaw = YAW_SIGN * dx * scale * YAW_SAMPLE_PER_DEG;
            write_float(camera + 0x166c, read_float(camera + 0x166c) + yaw);
            write_float(camera + 0x1670, read_float(camera + 0x1670) + yaw);
        }
        pad = gr64(camera + 0x1970);
        if (pad) pad = gr64(pad + 0x60);
        if (pad) {
            /* pitch = -57.29578 * atan2(m4, m7) in degrees: set the matrix to the pitch the mouse has */
            rad = -pitch_deg * PI_F / 180.0f;
            write_float(pad + 0x3f50 + 0x10, sinf(rad));
            write_float(pad + 0x3f50 + 0x1c, cosf(rad));
        }
    }
    camera_original(c, entry);
    ignored = camera && fabsf(read_float(camera + 0x162c) - SENTINEL_PITCH) < 0.01f && fabsf(pitch_deg - SENTINEL_PITCH) > 1.0f;
    /* mouselook_trace=1: the pitch we set and what the camera holds after its update, to find the angle the
       view really has and the limits it stops at (about every third of a second) */
    {
        static int trace = -1;
        static unsigned n;
        if (trace < 0) trace = g_settings.mouselook_trace;
        if (trace && camera && ++n % 20 == 0)
            LOG("mouselook: ours %.1f | 162c %.1f 152c %.1f | head %.3f %.3f %.3f | 1b0 %.3f 1b4 %.3f 1b8 %.3f | 1774 %.1f 1788 %.1f\n",
                pitch_deg, read_float(camera + 0x162c), read_float(camera + 0x152c), read_float(camera + 0x18c),
                read_float(camera + 0x190), read_float(camera + 0x194), read_float(camera + 0x1b0),
                read_float(camera + 0x1b4), read_float(camera + 0x1b8), read_float(camera + 0x1774),
                read_float(camera + 0x1788));
    }
}

void inkypaint_mouselook_init(void) {
    /* The setting is not read yet here (the keyboard and mouse table is applied after startup), so the hook goes in
       on this executable and kbm_look_take is asked each frame: off, the wrapper only runs the original */
    if (inkypaint_any_title() || g_hle.kernel.title_id != INKYPAINT_TITLE_ID)
        return;
    if (CAMERA_UPDATE < g_code_lo || CAMERA_UPDATE >= g_code_hi || gr32(CAMERA_UPDATE) != CAMERA_WORD) {
        WARN("mouselook: the camera hook does not match this executable\n");
        return;
    }
    /* as inkypaint_display.c: retire the AOT body so every call enters the wrapper, before any guest thread runs */
    jit_code_changed(CAMERA_UPDATE, 4);
    camera_original = jit_wait(CAMERA_UPDATE);
    if (!camera_original) {
        WARN("mouselook: could not compile the camera hook\n");
        return;
    }
    g_disp[(CAMERA_UPDATE - g_code_lo) / 4] = camera_update;
    if (g_settings.mouselook_limit_up != 0) limit_up = fminf(fmaxf(g_settings.mouselook_limit_up, 1.0f), PITCH_LIMIT);
    if (g_settings.mouselook_limit_down != 0)
        limit_down = fminf(fmaxf(g_settings.mouselook_limit_down, -PITCH_LIMIT), -1.0f);
    LOG("mouselook: camera hook ready, used while native_mouse_camera is on\n");
}
