/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* The engine hook mechanism both games share. The two executables keep their own hook addresses, so each
   game's hooks live in a file of its own, gated by its title; this file holds the installer only. */
#ifndef INKYPAINT_HOOKS_H
#define INKYPAINT_HOOKS_H
#include "nx/runtime/guest_jit.h"
#include <stdint.h>
/* One hook into a game's executable: its guest address, the first four instruction words there (checked
   against the executable before anything is installed, so a build the addresses do not match is said and
   skipped, not broken), the wrapper that answers calls to the address, and the recompiled original the
   wrapper can call. */
typedef struct {
    uint64_t address;
    uint32_t words[4];
    GuestFn wrapper;
    GuestFn original;
    const char* name;
} EngineHook;
/* Checks h's address and words, then installs h's wrapper over the address's dispatch slot and keeps the
   recompiled original in h. Returns 0 when the address or the words do not match this executable, or when
   the original cannot be compiled, and says which hook in a warning. */
int inkypaint_hook_install(EngineHook* h);
/* A guest float at an address. */
float inkypaint_read_f32(uint64_t address);
void inkypaint_write_f32(uint64_t address, float value);
/* The environment setters share one body: zero the value the setter at entry points at in x2 when off, then
   run the record's original. a and b are the two records that share a wrapper, entry telling them apart, and
   b is NULL for a wrapper that serves one record. */
void inkypaint_env_set(CPU* c, uint64_t entry, int off, EngineHook* a, EngineHook* b);
#endif
