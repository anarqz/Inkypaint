/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* Splatoon 3 11.3.0 camera data. The wrapper's body is in inkypaint_mouselook_common.c and the shared
   init is in inkypaint_mouselook.c. This file holds only what this game supplies.

   0xa8fbe20 is the player camera's main update (x0 the PlayerCamera). Its view vector is
   camera+0x18c/+0x190/+0x194, and that vector is the stable rendered direction: every writer rotates or
   normalizes the current value, and no writer restores an absolute direction. The wrapper turns it about
   world +Y after the update, so the turn is one to one and has no per-pass smoothing.

   The pitch the update takes from the controller's attitude matrix at [[camera+0x1970]+0x60]+0x3f50 is
   stored at camera+0x162c, which the wrapper sets to the pitch the mouse has turned to through the matrix,
   so the game's limits still apply. */
#include "nx/runtime/inkypaint_mouselook.h"
#include "nx/runtime/inkypaint_mouselook_common.h"
#include "nx/runtime/driver/inkypaint.h"

/* one heading, turned in place: a zero pivot is the world origin */
static const MouselookTurn g_turns_0100[] = {{0, 0, 0x18c, 0}};

MouselookGame g_mouselook_0100 = {
    .title_id = INKYPAINT_TITLE_ID,
    .name = "camera",
    .hook = {.address = 0xa8fbe20, .words = {0xd104c3ff, 0x6d093bef, 0x6d0a33ed, 0x6d0b2beb}},
    .camera =
        {
            .pitch_off = 0x162c,
            .sensor_off = 0x1970,
            .sensor_link = 0x60,
            .view_off = 0x18c,
            .turns = g_turns_0100,
            .turns_n = 1,
            .limit_up = 60.0f,
            .limit_down = -PITCH_LIMIT,
        },
};
