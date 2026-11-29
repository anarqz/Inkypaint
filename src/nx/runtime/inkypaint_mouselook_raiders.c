/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The raiders build (product.100) camera data. The wrapper's body is in inkypaint_mouselook_common.c and
   the shared init is in inkypaint_mouselook.c. This file holds only what this game supplies.

   0xa47f220 is the player camera's main update (x0 the camera). The wrapper turns the view vector
   camera+0x198/+0x1a0 about world +Y after the update, by the mouse's whole turn. This field is the one
   that reaches the picture: a run with this turn moved the view, and a run that turned the eye/interest
   pair instead did not move the horizontal view at all (2026-11-29). The update builds its own look
   direction and transform before the hook returns, so this turn is not part of that transform. But the
   write is after the update and before the render, and the picture reads this field, so the presented
   frame has the turn. It is not a frame late.

   The update's look direction is built from the eye at camera+0x70 and the interest point behind the
   pointer at camera+0x60, and camera+0x198 is the degenerate fallback of that build. The eye/interest pair
   was turned after the update, together with the chased interest target camera+0x1674 about the chased eye
   target camera+0x1680, on the theory that the next pass would keep the turn. It did not: the horizontal
   view did not move. The chase and reset overwrite that pair before it reaches the picture, or the picture
   reads another field. Do not repeat that change without a trace of the rendered direction.

   The pitch the update takes from the controller's attitude matrix at [[camera+0x1828]+0x68]+0x3f50 is
   stored at camera+0x15c8, which the wrapper sets to the pitch the mouse has turned to, so the game's
   limits still apply. The pitch the game RENDERS is the elevation of the eye-to-interest direction, so the
   screen-space factor reads that direction.

   The game renders an eye/interest height pair that a spline chases, and the chase's parameter is the
   sensor-side tilt at camera+0x178. With no motion data that pipeline holds its stale value, so at an
   engage the chase runs its angle (camera+0x15c0) to its up target of -75 and the camera looks at the sky.
   The wrapper holds the tilt at rest through the sentinel and once at engage, so the chase starts from its
   near-level default instead. */
#include "nx/runtime/inkypaint_mouselook.h"
#include "nx/runtime/inkypaint_mouselook_common.h"
#include "nx/runtime/driver/inkypaint.h"

/* one heading, turned in place: a zero pivot is the world origin */
static const MouselookTurn g_turns_0400[] = {{0, 0, 0x198, 0}};

MouselookGame g_mouselook_0400 = {
    .title_id = INKYPAINT_RAIDERS_TITLE_ID,
    .name = "raiders camera",
    .hook = {.address = 0xa47f220, .words = {0xd503237f, 0xd10603ff, 0x6d0e3bef, 0x6d0f33ed}},
    .camera =
        {
            .pitch_off = 0x15c8,
            .sensor_off = 0x1828,
            .sensor_link = 0x68,
            .view_off = 0x198,
            .hold_off = 0x178,
            .angle_off = 0x15c0,
            .eye_off = 0x70,
            .interest_ptr_off = 0x60,
            .turns = g_turns_0400,
            .turns_n = 1,
            .limit_up = 60.0f,
            .limit_down = -PITCH_LIMIT,
        },
};
