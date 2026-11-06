/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/hle/hle.h"
#include "hle/hook/hooks.hook.h"
#include <assert.h>
#include <stdarg.h>

Hle g_hle;
HleHost g_host;
static int locked, allocations, handles;
void pm_lock(PMutex* m) { assert(m == &g_host.vi.lock && !locked); locked = 1; }
void pm_unlock(PMutex* m) { assert(m == &g_host.vi.lock && locked); locked = 0; }
void fatal(const char* format, ...) { (void)format; abort(); }
u64 kmem_alloc(u64 size, u32 state, u32 perm) {
    assert(locked && size == 0x1000 && state == MS_KERNEL && perm == PERM_RW);
    allocations++;
    return 0x1000;
}
u32 ev_handle(u32 event) { assert(locked && event == 77); handles++; return 0x8001; }
int main(void) {
    u8 memory[0x2000];
    CPU c = {0}; c.mem = memory;
    memset(memory, 0xa5, sizeof memory);
    assert(native_vi_open_display(&c, 16) != 0);
    g_hle.hook.nv_initialized = 1;
    native_vi_initialize(&c);
    native_vi_initialize(&c);
    assert(allocations == 1 && g_hle.hook.vi_refs == 2);
    assert(native_vi_open_display(&c, 16) == 0);
    u64 display = snx_ld_le64(memory + 16);
    assert(display == 0x1000 && memory[15] == 0xa5 && memory[24] == 0xa5);
    assert(native_vi_create_layer(&c, 32, display + 1) != 0);
    assert(native_vi_create_layer(&c, 32, display) == 0);
    u64 layer = snx_ld_le64(memory + 32);
    assert(layer == 0x1008);
    assert(native_vi_create_layer(&c, 40, display) != 0);
    assert(native_vi_native_window(&c, 48, layer) == 0);
    assert(snx_ld_le64(memory + 48) == 0x1010);
    assert(native_vi_hdr_status(&c, 64, 68, 76, display) == 0);
    assert(memory[63] == 0xa5 && memory[64] == 0 && memory[65] == 0xa5);
    assert(snx_ld_le32(memory + 68) == 0 && memory[72] == 0xa5);
    assert(snx_ld_le16(memory + 76) == 0 && memory[78] == 0xa5);
    assert(native_vi_paper_white(&c, 80, display) == 0);
    assert(snx_ld_le16(memory + 80) == 203 && memory[82] == 0xa5);
    assert(native_vi_vrr_supported(&c, 84, display) == 0);
    assert(memory[84] == 0 && memory[85] == 0xa5);
    assert(native_vi_set_vrr(&c, display, 1) == 0);
    assert(native_vi_swap_interval(&c, layer, 1, 2) == 0);
    assert(g_hle.hook.vi_swap_min == 1 && g_hle.hook.vi_swap_max == 2);
    assert(native_vi_swap_interval(&c, layer, 2, 1) != 0);
    assert(native_vi_clear_swap_interval(&c, layer) == 0);
    assert(native_vi_hdr_luminance(&c, layer, 0, 1000) == 0);
    assert(native_vi_vsync_event(&c, 128, display) != 0 && handles == 0);
    g_hle.vi.vsync = 77;
    assert(native_vi_vsync_event(&c, 128, display) == 0 && handles == 1);
    assert(snx_ld_le64(memory + 128) == 128 && snx_ld_le64(memory + 136) == 128);
    assert(memory[128 + 0x10] == 1 && memory[128 + 0x11] == 1 && memory[128 + 0x12] == 1);
    assert(snx_ld_le32(memory + 128 + 0x14) == 0x8001);
    assert(snx_ld_le32(memory + 128 + 0x18) == 0 && memory[128 + 0x28] == 2);
    assert(memory[127] == 0xa5 && memory[176] == 0xa5);
    native_vi_finalize(&c);
    assert(native_vi_native_window(&c, 48, layer) == 0);
    native_vi_destroy_layer(&c, layer);
    assert(native_vi_native_window(&c, 48, layer) != 0);
    native_vi_close_display(&c, display);
    assert(native_vi_hdr_status(&c, 64, 68, 76, display) != 0);
    native_vi_finalize(&c);
    assert(g_hle.hook.vi_refs == 0 && !g_hle.hook.vi_layer_live);
    native_vi_initialize(&c);
    assert(allocations == 1); /* reuse the process-owned opaque token page */
    native_vi_finalize(&c);
    assert(!locked);
    return 0;
}
