/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The camera wrapper both games' mouselook files share. Each game names its camera update's address,
   prologue words and the camera object's field offsets. Both games turn the same way: the wrapper rotates the
   camera's view vector by the mouse's whole turn after the update, so the turn is one to one and does not go
   through the game's per-pass gyro sample filter. The pitch comes from the controller's attitude matrix whose
   +0x10/+0x1c entries the wrapper owns, and a camera that holds its sentinel pitch ignores the attitude until
   it engages again. */
#ifndef INKYPAINT_MOUSELOOK_COMMON_H
#define INKYPAINT_MOUSELOOK_COMMON_H
#include "nx/runtime/inkypaint_hooks.h"

#define BASE_DEG    0.06f /* degrees per count at 100%, as kbm.c's motion aim */
#define PI_F        3.14159265358979f
#define YAW_SIGN    (-1.0f)
#define PITCH_SIGN  (1.0f)
/* Both axes turn the same angle for the same count at 100% vertical sensitivity. The setting
   mouselook_vertical_sensitivity scales the vertical one on top of this. */
#define PITCH_GAIN 1.0f
#define PITCH_LIMIT 80.0f /* mouselook_up and mouselook_down set the two ends, in degrees */
#define SENTINEL_PITCH (-90.0f) /* what the camera holds as its pitch while it ignores the attitude */

typedef struct MouselookCam {
    /* The camera object's field offsets: the pitch it holds in degrees while it reads the attitude, the
       link to the controller's sensor block (sensor_off on the camera, sensor_link on the link), and the
       view vector. hold_off names a sensor-side tilt parameter the wrapper holds at zero through the
       sentinel and once at engage, and angle_off the angle the game chases with it, for the trace: both 0
       when the game has no such path. */
    uint32_t pitch_off, sensor_off, sensor_link, view_off, hold_off, angle_off;
    /* The wrapper's state: the pitch the mouse has turned to, the limits, the sentinel state of the last
       pass, and the trace. */
    float pitch_deg, limit_up, limit_down;
    float trace_dx, trace_dy; /* the mouse counts the trace's last log covers, to measure degrees per count */
    int trace, was_hold;
    unsigned trace_n;
} MouselookCam;

/* The camera update's wrapper body. The per-game file installs a hook whose wrapper calls this with its
   camera table and hook. */
void inkypaint_mouselook_update(CPU* c, uint64_t entry, MouselookCam* m, EngineHook* hook);
/* Reads mouselook_limit_up and mouselook_limit_down into the camera table's limits. */
void inkypaint_mouselook_limits(MouselookCam* m);
#endif
