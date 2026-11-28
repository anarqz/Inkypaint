/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/runtime/inkypaint_hooks.h"
#include "nx/runtime/loader.h"
#include "nx/runtime/platform/log.h"
#include "nx/memory/mem.h"
#include <string.h>

int inkypaint_hook_install(EngineHook* h) {
    if ((h->address & 3) || h->address < g_code_lo || h->address >= g_code_hi || g_code_hi - h->address < 16 ||
        gr32(h->address) != h->words[0] || gr32(h->address + 4) != h->words[1] ||
        gr32(h->address + 8) != h->words[2] || gr32(h->address + 12) != h->words[3]) {
        WARN("hooks: engine hook %s does not match this executable\n", h->name);
        return 0;
    }
    jit_code_changed(h->address, 4);
    h->original = jit_wait(h->address);
    if (!h->original) {
        WARN("hooks: engine hook %s has no recompiled original\n", h->name);
        return 0;
    }
    g_disp[(h->address - g_code_lo) / 4] = h->wrapper;
    LOG("hooks: engine hook %s ready\n", h->name);
    return 1;
}
float inkypaint_read_f32(uint64_t address) {
    uint32_t bits = gr32(address);
    float value;
    memcpy(&value, &bits, 4);
    return value;
}
void inkypaint_write_f32(uint64_t address, float value) {
    uint32_t bits;
    memcpy(&bits, &value, 4);
    gw32(address, bits);
}
void inkypaint_env_set(CPU* c, uint64_t entry, int off, EngineHook* a, EngineHook* b) {
    if (off && c->x[2]) gw32(c->x[2], 0);
    (b && entry == b->address ? b : a)->original(c, entry);
}
