/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/hle/hle.h"
#include "hle/hook/hooks.hook.h"
#include "nx/runtime/platform/log.h"
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>

Hle g_hle;
static jmp_buf failed;
static int expect_fatal;
void logf_(int level, const char* format, ...) { (void)level; (void)format; }
void fatal(const char* format, ...) {
    (void)format;
    if (expect_fatal) longjmp(failed, 1);
    abort();
}
#define REJECT(call) do { expect_fatal = 1; if (!setjmp(failed)) { call; abort(); } expect_fatal = 0; } while (0)
int main(void) {
    u8 memory[256];
    CPU cpu = {0}; cpu.mem = memory;
    memset(memory, 0x5a, sizeof memory);
    nv_set_allocator(&cpu, 1, 2, 3, 4);
    nv_set_devtools_allocator(&cpu, 5, 6, 7, 8);
    nv_get_allocator(&cpu, 16, 24, 32, 40);
    for (unsigned i = 0; i < 4; i++) assert(snx_ld_le64(memory + 16 + 8 * i) == i + 1);
    nv_get_devtools_allocator(&cpu, 16, 24, 32, 40);
    for (unsigned i = 0; i < 4; i++) assert(snx_ld_le64(memory + 16 + 8 * i) == i + 5);
    REJECT(nv_init_check(&cpu));
    REJECT(nv_graphics_system_check(&cpu, 0, 0));
    REJECT(nv_initialize_graphics(&cpu, 0, 0x8000));
    REJECT(nv_initialize_graphics(&cpu, 0x8000, 0));
    REJECT(nv_initialize_graphics(&cpu, 0x1001, 0x8000));
    REJECT(nv_initialize_graphics(&cpu, 0x1000, 0x7000));
    REJECT(nv_initialize_graphics(&cpu, 0xfffffffffffff000ull, 0x8000));
    nv_graphics_memory_info(&cpu, 128);
    for (unsigned i = 128; i < 192; i++) assert(memory[i] == 0);
    assert(memory[127] == 0x5a && memory[192] == 0x5a);
    nv_initialize_graphics(&cpu, 0x80000000, 0x400000);
    nv_init_check(&cpu);
    REJECT(nv_initialize_graphics(&cpu, 0x90000000, 0x400000));
    nv_graphics_memory_info(&cpu, 128);
    assert(snx_ld_le64(memory + 128) == 0x400000);
    assert(snx_ld_le64(memory + 136) == 0);
    assert(snx_ld_le64(memory + 144) == 0x400000);
    for (unsigned i = 152; i < 192; i++) assert(memory[i] == 0);
    assert(memory[127] == 0x5a && memory[192] == 0x5a);
    nv_finalize_graphics(&cpu);
    REJECT(nv_init_check(&cpu));
    nv_graphics_memory_info(&cpu, 128);
    for (unsigned i = 128; i < 192; i++) assert(memory[i] == 0);
    nv_get_allocator(&cpu, 16, 24, 32, 40);
    for (unsigned i = 0; i < 4; i++) assert(snx_ld_le64(memory + 16 + 8 * i) == i + 1);
    nv_initialize_graphics(&cpu, 0x80000000, 0x8000);
    nv_finalize_graphics(&cpu);
    nv_initialize_graphics(&cpu, 0, 0);
    nv_init_check(&cpu);
    nv_graphics_system_check(&cpu, 0, 0);
    nv_graphics_memory_info(&cpu, 128);
    for (unsigned i = 128; i < 192; i++) assert(memory[i] == 0);
    REJECT(nv_initialize_graphics(&cpu, 0, 0));
    nv_finalize_graphics(&cpu);
    REJECT(nv_graphics_system_check(&cpu, 0, 0));
    return 0;
}
