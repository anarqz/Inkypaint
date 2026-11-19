/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The camera wrapper both games' mouselook files share. Each game names its camera update's address and
   prologue words, the camera object's field offsets, and how a yaw turn enters its input path: 0100 keeps
   a per-pass gyro sample that an earlier pass writes, the raiders build recomputes the sample inside the
   update from the sensor's angular velocity. What is the same in both: the mouse's counts become one turn
   (never a rate), the pitch comes from the controller's attitude matrix whose +0x10/+0x1c entries the
   wrapper owns, and a camera that holds its sentinel pitch ignores the attitude until it engages again. */
#ifndef INKYPAINT_MOUSELOOK_COMMON_H
#define INKYPAINT_MOUSELOOK_COMMON_H
#include "nx/runtime/inkypaint_hooks.h"

#define BASE_DEG           0.06f /* degrees per count at 100%, as kbm.c's motion aim */
#define PI_F               3.14159265358979f
#define YAW_SAMPLE_PER_DEG 0.00637f /* the 60 fps calibration's feel: one run confirms each game's unit */
#define YAW_SIGN           (-1.0f)
#define PITCH_SIGN         (1.0f)
/* The pitch is the user's feel: vertical felt larger than horizontal. */
#define PITCH_GAIN 0.85f
#define PITCH_LIMIT 80.0f /* mouselook_up and mouselook_down set the two ends, in degrees */
#define SENTINEL_PITCH (-90.0f) /* what the camera holds as its pitch while it ignores the attitude */

typedef struct MouselookCam {
    /* The camera object's field offsets: the pitch it holds in degrees while it reads the attitude, the
       link to the controller's sensor block (sensor_off on the camera, sensor_link on the link), and the
       view vector, for the trace. hold_off names a sensor-side tilt parameter the wrapper holds at zero
       through the sentinel and once at engage, and angle_off the angle the game chases with it, for the
       trace: both 0 when the game has no such path. */
    uint32_t pitch_off, sensor_off, sensor_link, view_off, hold_off, angle_off;
    /* The game's yaw input path: yaw_add puts one turn in (never a rate), yaw_take_back undoes what the
       update consumed while it ran. yaw_take_back can be null. */
    void (*yaw_add)(struct MouselookCam* m, uint64_t camera, uint64_t sensor, float yaw, float rad);
    void (*yaw_take_back)(struct MouselookCam* m, uint64_t camera, uint64_t sensor);
    /* The wrapper's state: the pitch the mouse has turned to, the limits, what the last yaw_add left for
       yaw_take_back, the sentinel state of the last pass, and the trace. */
    float pitch_deg, limit_up, limit_down, inj_a, inj_b;
    int trace, was_hold;
    unsigned trace_n;
} MouselookCam;

/* The camera update's wrapper body. The per-game file installs a hook whose wrapper calls this with its
   camera table and hook. */
void inkypaint_mouselook_update(CPU* c, uint64_t entry, MouselookCam* m, EngineHook* hook);
/* Reads mouselook_limit_up and mouselook_limit_down into the camera table's limits. */
void inkypaint_mouselook_limits(MouselookCam* m);
#endif
