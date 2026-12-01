/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* Splatoon 3 12.0.1: the light bar of a DualSense or DualShock 4 shows the ink color of the player's team.
   The team color manager is at [[0xdf37490]] (a GOT slot in main). It keeps groups of four sets of 0x12c bytes, each
   set with the color of its TeamColorDataSet row as RGBA floats from 0 to 1 at +0x110 (stored at 0x93d2790). The
   group at +0x2b8 follows the scene, and its set index is a team index: the provider at 0x934ce80 and the player HUD
   at 0xa8a32ac take set[team], team being the s32 at Player+0x6b8 (0 Alpha, 1 Bravo, 2 Charlie, 3 or -1 none).
   The local player is [[X+0x108]+8]: the HUD and 0xa356044 add 2 * -0x11c42 + 0x2388c, which is 8. A search of
   main's GOT for that path found one X, the static object that the GOT slot 0xdf33560 points to. In the plaza it gave team 1,
   and set 1 held the player's ink both times. The game fills the
   sets at start with default rows, so the read is never empty after init. Reads are best effort, like the presence. */
#include "nx/runtime/inkypaint_teamlight.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/platform/gamepad.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"
#include "nx/memory/mem.h"
#include "common/utilities/common.h"
#include <string.h>

#define TEAMCOLOR_SLOT 0xdf37490ull
#define PLAYERS_SLOT   0xdf33560ull
#define SET_RGBA(team) (0x2b8ull + (u64)(team) * 0x12c + 0x110)

static u32 g_shown = 0xffffffffu; /* the 0xRRGGBB on the pads now, or none */

static int readable(u64 a, u64 size) {
    MemBlock b;
    if (!a || a >= AS_SIZE || size > AS_SIZE - a) return 0;
    mem_query(a, &b);
    return (b.perm & PERM_R) && a >= b.addr && size <= b.size - (a - b.addr);
}
static u64 follow(u64 a) { return a && readable(a, 8) ? gr64(a) : 0; }
static u8 to_byte(float c) { return c != c || c <= 0 ? 0 : c >= 1 ? 255 : (u8)(c * 255.0f + 0.5f); }

void inkypaint_teamlight_tick(void) {
    u64 mgr;
    float rgba[4];
    u32 rgb;
    if (inkypaint_any_title() || g_hle.kernel.title_id != INKYPAINT_TITLE_ID) return;
    u64 player = follow(follow(follow(PLAYERS_SLOT) + 0x108) + 8);
    int team = player && readable(player + 0x6b8, 4) ? (int)gr32(player + 0x6b8) : -1;
    if (team < 0 || team > 2) return; /* no player, or no team: keep the last color */
    mgr = follow(follow(TEAMCOLOR_SLOT));
    if (!mgr || !readable(mgr + SET_RGBA(team), sizeof rgba)) return;
    memcpy(rgba, GP(mgr + SET_RGBA(team)), sizeof rgba);
    rgb = (u32)to_byte(rgba[0]) << 16 | (u32)to_byte(rgba[1]) << 8 | to_byte(rgba[2]);
    if (!rgb) return; /* not filled yet */
    /* every second, so a pad that connects later takes the color too */
    gamepad_led((u8)(rgb >> 16), (u8)(rgb >> 8), (u8)rgb);
    if (rgb != g_shown) LOG("inkypaint: team %d color %06x on the gamepad lights\n", team, rgb);
    g_shown = rgb;
}
