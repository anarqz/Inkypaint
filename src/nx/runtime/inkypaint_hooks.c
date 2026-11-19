/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/runtime/inkypaint_hooks.h"
#include "nx/runtime/inkypaint_graphics.h"
#include "nx/runtime/inkypaint_graphics_raiders.h"
#include "nx/runtime/loader.h"
#include "nx/runtime/platform/log.h"
#include "nx/memory/mem.h"
#include <string.h>

int inkypaint_hook_install(EngineHook* h) {
    if (h->address < g_code_lo || h->address + 16 >= g_code_hi || gr32(h->address) != h->words[0] ||
        gr32(h->address + 4) != h->words[1] || gr32(h->address + 8) != h->words[2] ||
        gr32(h->address + 12) != h->words[3]) {
        WARN("hooks: engine hook %s does not match this executable\n", h->name);
        return 0;
    }
    jit_code_changed(h->address, 4);
    h->original = jit_wait(h->address);
    if (!h->original) return 0;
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
void inkypaint_engine_init(void) {
    inkypaint_graphics_init();
    inkypaint_graphics_raiders_init();
}
