/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The camera wrapper that every supported game shares. A game supplies only its data: the update's
   address and first four words, the camera object's field offsets, and the points the mouse turns.
   The body turns the view after the update by the mouse's whole turn, so the turn is one to one and does
   not go through the game's per-pass gyro filter. The pitch comes from the controller's attitude matrix
   whose +0x10/+0x1c entries the wrapper owns, and a camera that holds its sentinel pitch ignores the
   attitude until it engages again. */
#ifndef INKYPAINT_MOUSELOOK_COMMON_H
#define INKYPAINT_MOUSELOOK_COMMON_H
#include "nx/runtime/inkypaint_hooks.h"

#define PITCH_LIMIT 80.0f /* mouselook_up and mouselook_down set the two ends, in degrees */

/* One rotation about world +Y. The pivot is inline at pivot_off, or behind the pointer at pivot_ptr. A zero
   pivot is the world origin, which turns a direction in place. The point is inline at point_off, or behind
   the pointer at point_ptr. Only x and z change, and y stays. */
typedef struct {
    uint32_t pivot_off, pivot_ptr;
    uint32_t point_off, point_ptr;
} MouselookTurn;

typedef struct MouselookCam {
    /* The camera object's field offsets: the pitch it holds in degrees while it reads the attitude, the
       link to the controller's sensor block (sensor_off on the camera, sensor_link on the link), and the
       view vector the trace prints. hold_off names a camera-side tilt parameter the wrapper holds at zero
       through the sentinel and once at engage, and angle_off the angle the game chases with it, for the
       trace: both 0 when the game has no such path. */
    uint32_t pitch_off, sensor_off, sensor_link, view_off, hold_off, angle_off;
    /* A camera whose rendered pitch is not its pitch field stores the rendered direction as an eye point and
       an interest point: eye_off is the camera's inline eye vector and interest_ptr_off the offset of the
       pointer to the interest point. Both 0 when the pitch field is the rendered pitch. */
    uint32_t eye_off, interest_ptr_off;
    /* The points the mouse turns, in the order to turn them. A game with one stable heading has one entry
       about the origin. A game that renders an eye-to-interest direction turns the interest point about the
       eye, and the chased interest target about the eye target, so the next pass keeps the turn. */
    const MouselookTurn* turns;
    unsigned turns_n;
    /* The wrapper's state: the pitch the mouse has turned to, the limits, the sentinel state of the last
       pass, and the trace. */
    float pitch_deg, limit_up, limit_down;
    float trace_dx, trace_dy; /* the mouse counts the trace's last log covers, to measure degrees per count */
    int was_hold;
    unsigned trace_n;
} MouselookCam;

/* One game's camera: its identity, its hook (the init fills wrapper and name), and its data. */
typedef struct {
    uint64_t title_id;
    const char* name;
    EngineHook hook;
    MouselookCam camera;
} MouselookGame;

/* The camera update's wrapper body. The shared init installs a hook whose wrapper calls this with its
   game's camera table and hook. */
void inkypaint_mouselook_update(CPU* c, uint64_t entry, MouselookCam* m, EngineHook* hook);
/* Reads mouselook_limit_up and mouselook_limit_down into the camera table's limits. */
void inkypaint_mouselook_limits(MouselookCam* m);
#endif
