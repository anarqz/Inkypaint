/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* Supported game identities. Splatoon 3's executable hooks remain guarded by INKYPAINT_TITLE_ID;
   Raiders uses the generic runtime and its own title ID, settings and compiled module. */
#ifndef INKYPAINT_TARGET_H
#define INKYPAINT_TARGET_H

#include "nx/runtime/driver/container.h"

#define INKYPAINT_TITLE_ID 0x0100C2500FC20000ull     /* the base game */
#define INKYPAINT_RAIDERS_TITLE_ID 0x0400380020056000ull
#define INKYPAINT_UPDATE_ID 0x0100C2500FC20800ull    /* its update */
#define INKYPAINT_UPDATE_VERSION 2883584ull          /* v2883584, the update's content meta for 12.0.1 */
#define INKYPAINT_UPDATE_NAME "12.0.1"
/* the first 20 bytes of the build ID of 12.0.1's main, the executable every engine hook and LinkSol are made for */
#define INKYPAINT_MAIN_BUILD_ID                                                                                        \
    {0x90, 0x55, 0x0d, 0x91, 0x01, 0xb0, 0x15, 0x32, 0x5e, 0x1a, 0x1c, 0x2d, 0x41, 0x95, 0xad, 0xb4, 0x62, 0x42, 0x2d, 0x52}

/* 1 when INKYPAINT_ANY_TITLE is set in the environment: the test suite's synthetic programs and homebrew go through
   the driver as they do upstream. Nothing a player does sets it */
int inkypaint_any_title(void);
/* The games accepted by the player-facing extraction and recompilation paths. */
int inkypaint_supported_title(SnxU64 title);
/* 0 when dump is Splatoon 3's base with the 12.0.1 update over it, else nonzero with a line saying what is wrong
   and what to give instead */
int inkypaint_check_dump(const SnxDump* dump);
/* 1 when the draws of a vertex program are left out for a title: skip_render_map.ini, a line "<title id in hex> =
   <program's hash>, ..." for each game whose programs the host's GPU cannot take. The console's rasterizer drops the
   primitive that a NaN or infinite position describes, and an NVIDIA GPU stops responding on one, so the renderer
   leaves those draws out (runtime/settings.txt's skip_draw_program, which names one program at a time) */
int inkypaint_skip_draw(SnxU64 title, SnxU64 program);

#endif
