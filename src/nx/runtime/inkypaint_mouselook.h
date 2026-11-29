/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#ifndef INKYPAINT_MOUSELOOK_H
#define INKYPAINT_MOUSELOOK_H
#include "nx/runtime/inkypaint_mouselook_common.h"
/* After loader_load and jit_init, before any guest thread starts. With native_mouse_camera on, hooks the
   player camera's per-frame aim update so the taken mouse turns it directly. Off, nothing is hooked. */
void inkypaint_mouselook_init(void);
/* The per-game data, one table for each supported title. The shared init picks the entry for the running
   title. Each file holds only data: the update address, its four prologue words, and the field offsets. */
extern MouselookGame g_mouselook_0100;
extern MouselookGame g_mouselook_0400;
#endif
