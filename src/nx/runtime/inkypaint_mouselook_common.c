/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/runtime/inkypaint_mouselook_common.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/kbm.h"
#include "nx/runtime/platform/log.h"
#include "nx/memory/mem.h"
#include <math.h>

#define BASE_DEG       0.06f /* degrees per count at 100%, as kbm.c's motion aim */
#define PI_F           3.14159265358979f
#define YAW_SIGN       (-1.0f)
#define SENTINEL_PITCH (-90.0f) /* what the camera holds as its pitch while it ignores the attitude */

/* The controller's attitude block on the sensor: the wrapper owns the +0x10/+0x1c entries, and the game
   reads its pitch from them (-57.29578 * atan2 of the two). */
#define ATTITUDE 0x3f50

/* Rotates the view vector at view_off about world +Y by degrees. This is the game's own turn axis and sense
   (its rotation block turns by its yaw accumulator the same way), with no per-pass decay, so the movement is
   one to one with the mouse. */
static void turn_view(MouselookCam* m, uint64_t camera, float degrees) {
    uint64_t at = camera + m->view_off;
    float a = degrees * PI_F / 180.0f, s = sinf(a), c = cosf(a);
    float x = inkypaint_read_f32(at), z = inkypaint_read_f32(at + 8);
    inkypaint_write_f32(at, x * c + z * s);
    inkypaint_write_f32(at + 8, -x * s + z * c);
}

void inkypaint_mouselook_update(CPU* c, uint64_t entry, MouselookCam* m, EngineHook* hook) {
    uint64_t camera = c->x[0], sensor = 0;
    float dx, dy, view_turn = 0.0f;
    int hold, trace = g_settings.mouselook_trace;
    /* While the camera holds its sentinel pitch it ignores the attitude (a screen being entered, an init):
       the matrix stays level, and the mouse's pitch starts again from level, as a controller held at rest
       does. Otherwise the stale pitch of the last screen is what the camera jumps to when it engages */
    hold = camera && fabsf(inkypaint_read_f32(camera + m->pitch_off) - SENTINEL_PITCH) < 0.01f;
    sensor = camera ? gr64(camera + m->sensor_off) : 0;
    if (sensor) sensor = gr64(sensor + m->sensor_link);
    if (kbm_look_take(&dx, &dy) && camera) {
        float scale = BASE_DEG * (float)g_settings.camera_sensitivity / 100.0f;
        float sy = (float)g_settings.camera_vertical_sensitivity / 100.0f;
        if (trace) {
            m->trace_dx += dx;
            m->trace_dy += dy;
        }
        m->pitch_deg -= dy * scale * sy * (g_settings.mouse_invert_vertical ? -1.0f : 1.0f);
        m->pitch_deg = fminf(fmaxf(m->pitch_deg, m->limit_down), m->limit_up);
        if (dx != 0) view_turn = YAW_SIGN * dx * scale;
        if (sensor) {
            float rad = -m->pitch_deg * PI_F / 180.0f;
            inkypaint_write_f32(sensor + ATTITUDE + 0x10, sinf(rad));
            inkypaint_write_f32(sensor + ATTITUDE + 0x1c, cosf(rad));
        }
    }
    if (hold) {
        /* after the mouse's turn, so a turn that arrives during the transition is consumed and the matrix
           the camera engages with is level */
        m->pitch_deg = 0;
        if (sensor) {
            inkypaint_write_f32(sensor + ATTITUDE + 0x10, 0.0f);
            inkypaint_write_f32(sensor + ATTITUDE + 0x1c, 1.0f);
        }
        /* a camera-side tilt parameter the game's rendered pitch chases: hold it at rest, or the stale
           value of the last screen drives the chase into the sky when the camera engages */
        if (m->hold_off) inkypaint_write_f32(camera + m->hold_off, 0.0f);
    } else if (m->was_hold && m->hold_off) {
        /* the camera engages: hold the tilt once more, so the chase it runs this pass starts from rest */
        inkypaint_write_f32(camera + m->hold_off, 0.0f);
    }
    m->was_hold = hold;
    hook->original(c, entry);
    if (view_turn != 0.0f) {
        /* The vertical is the reference axis. A yaw of one degree covers only cos(pitch) degrees on the screen,
           so the horizontal turn is divided by that cosine. The vertical turn stays the calibrated one, and both
           axes cover the same distance on the screen at any tilt without the whole camera slowing down. The
           pitch is the clamped one of this pass, after the hold has reset it. */
        if (g_settings.screen_space_camera_turn)
            view_turn /= fmaxf(cosf(m->pitch_deg * PI_F / 180.0f), 0.05f);
        turn_view(m, camera, view_turn);
    }
    /* mouselook_trace=1: the pitch we set, what the camera holds after its update, the tilt parameter and
       the angle the game chases with it when the game has them, and the view, about every third of a second */
    if (trace) {
        if (camera && ++m->trace_n % 20 == 0) {
            LOG("mouselook: ours %.1f | pitch %.1f | dx %.1f | dy %.1f | tilt %.3f | angle %.1f | view %.3f "
                "%.3f %.3f\n",
                m->pitch_deg, inkypaint_read_f32(camera + m->pitch_off), m->trace_dx, m->trace_dy,
                m->hold_off ? inkypaint_read_f32(camera + m->hold_off) : 0.0f,
                m->angle_off ? inkypaint_read_f32(camera + m->angle_off) : 0.0f,
                inkypaint_read_f32(camera + m->view_off), inkypaint_read_f32(camera + m->view_off + 4),
                inkypaint_read_f32(camera + m->view_off + 8));
            m->trace_dx = m->trace_dy = 0;
        }
    } else {
        m->trace_dx = m->trace_dy = 0;
    }
}

void inkypaint_mouselook_limits(MouselookCam* m) {
    if (g_settings.mouselook_limit_up != 0)
        m->limit_up = fminf(fmaxf(g_settings.mouselook_limit_up, 1.0f), PITCH_LIMIT);
    if (g_settings.mouselook_limit_down != 0)
        m->limit_down = fminf(fmaxf(g_settings.mouselook_limit_down, -PITCH_LIMIT), -1.0f);
}
