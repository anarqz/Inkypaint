/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/runtime/inkypaint_mouselook_common.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/kbm.h"
#include "nx/runtime/platform/log.h"
#include "nx/memory/mem.h"
#include <math.h>

/* The controller's attitude block on the sensor: the wrapper owns the +0x10/+0x1c entries, and the game
   reads its pitch from them (-57.29578 * atan2 of the two). */
#define ATTITUDE 0x3f50

void inkypaint_mouselook_update(CPU* c, uint64_t entry, MouselookCam* m, EngineHook* hook) {
    uint64_t camera = c->x[0], sensor = 0;
    float dx, dy, rad;
    int hold;
    m->inj_a = m->inj_b = 0;
    /* While the camera holds its sentinel pitch it ignores the attitude (a screen being entered, an init):
       keep the matrix level every pass, or the camera takes the stale pitch of the last screen when it
       engages again, and the mouse's pitch starts from level, as a controller held at rest does */
    hold = camera && fabsf(inkypaint_read_f32(camera + m->pitch_off) - SENTINEL_PITCH) < 0.01f &&
           fabsf(m->pitch_deg - SENTINEL_PITCH) > 1.0f;
    sensor = camera ? gr64(camera + m->sensor_off) : 0;
    if (sensor) sensor = gr64(sensor + m->sensor_link);
    if (hold) {
        m->pitch_deg = 0;
        if (sensor) {
            inkypaint_write_f32(sensor + ATTITUDE + 0x10, 0.0f);
            inkypaint_write_f32(sensor + ATTITUDE + 0x1c, 1.0f);
        }
        /* a sensor-side tilt parameter the game's rendered pitch chases: hold it at rest, or the stale
           value of the last screen drives the chase into the sky when the camera engages */
        if (m->hold_off) inkypaint_write_f32(camera + m->hold_off, 0.0f);
    } else if (m->was_hold && m->hold_off) {
        /* the camera engages: hold the tilt once more, so the chase it runs this pass starts from rest */
        inkypaint_write_f32(camera + m->hold_off, 0.0f);
    }
    m->was_hold = hold;
    if (kbm_look_take(&dx, &dy) && camera) {
        float scale = BASE_DEG * (float)g_settings.camera_sensitivity / 100.0f;
        float sy = (float)g_settings.camera_vertical_sensitivity / 100.0f;
        m->pitch_deg -= PITCH_GAIN * PITCH_SIGN * dy * scale * sy * (g_settings.mouse_invert_vertical ? -1.0f : 1.0f);
        m->pitch_deg = fminf(fmaxf(m->pitch_deg, m->limit_down), m->limit_up);
        rad = -m->pitch_deg * PI_F / 180.0f;
        if (dx != 0) m->yaw_add(m, camera, sensor, YAW_SIGN * dx * scale * YAW_SAMPLE_PER_DEG, rad);
        if (sensor) {
            inkypaint_write_f32(sensor + ATTITUDE + 0x10, sinf(rad));
            inkypaint_write_f32(sensor + ATTITUDE + 0x1c, cosf(rad));
        }
    }
    hook->original(c, entry);
    if (m->yaw_take_back) m->yaw_take_back(m, camera, sensor);
    /* mouselook_trace=1: the pitch we set, what the camera holds after its update, the tilt parameter and
       the angle the game chases with it when the game has them, and the view, about every third of a second */
    if (m->trace < 0) m->trace = g_settings.mouselook_trace;
    if (m->trace && camera && ++m->trace_n % 20 == 0)
        LOG("mouselook: ours %.1f | pitch %.1f | tilt %.3f | angle %.1f | view %.3f %.3f %.3f\n", m->pitch_deg,
            inkypaint_read_f32(camera + m->pitch_off),
            m->hold_off ? inkypaint_read_f32(camera + m->hold_off) : 0.0f,
            m->angle_off ? inkypaint_read_f32(camera + m->angle_off) : 0.0f,
            inkypaint_read_f32(camera + m->view_off), inkypaint_read_f32(camera + m->view_off + 4),
            inkypaint_read_f32(camera + m->view_off + 8));
}

void inkypaint_mouselook_limits(MouselookCam* m) {
    if (g_settings.mouselook_limit_up != 0)
        m->limit_up = fminf(fmaxf(g_settings.mouselook_limit_up, 1.0f), PITCH_LIMIT);
    if (g_settings.mouselook_limit_down != 0)
        m->limit_down = fminf(fmaxf(g_settings.mouselook_limit_down, -PITCH_LIMIT), -1.0f);
}
