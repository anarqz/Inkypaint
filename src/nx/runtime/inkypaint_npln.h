/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#ifndef INKYPAINT_NPLN_H
#define INKYPAINT_NPLN_H
/* After loader_load and jit_init, before any guest thread starts. Hooks the game's own TLS client (gRPC with its
   embedded OpenSSL) so that NPLN's hello names no server while LinkSol serves it (linksol_unnamed). */
void inkypaint_npln_init(void);
#endif
