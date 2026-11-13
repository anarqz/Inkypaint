/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/hle/hle.h"
#include "hle/hook/hooks.hook.h"
#include "nx/hle/hook/hook.h"
#include "nx/hle/kernel/kernel.h"
#include "nx/runtime/platform/log.h"
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

Hle g_hle;
static jmp_buf failed;
static int expect_fatal;
void logf_(int level, const char* format, ...) { (void)level; (void)format; }
void fatal(const char* format, ...) {
    (void)format;
    if (expect_fatal) longjmp(failed, 1);
    abort();
}
/* The boot that nv_initialize_graphics runs: the game's nn::gs::sdk::BootGraphicsSystem, with the pool it got */
#define BOOT_FN 0x7100001000ull
static u64 boot_calls, boot_memory, boot_size;
u64 kernel_find_symbol_exact(const char* name) {
    return strcmp(name, "_ZN2nn2gs3sdk18BootGraphicsSystemEPvm") ? 0 : BOOT_FN;
}
void hook_guest_call(CPU* c, u64 fn, u64 a0, u64 a1, u64 a2, u64 a3) {
    (void)c;
    assert(fn == BOOT_FN && a2 == 0 && a3 == 0);
    boot_calls++;
    boot_memory = a0;
    boot_size = a1;
}
#define REJECT(call) do { expect_fatal = 1; if (!setjmp(failed)) { call; abort(); } expect_fatal = 0; } while (0)
/* the guest boot that nv_initialize_graphics runs once: nn::gs::sdk::BootGraphicsSystem, with the pool it got */
#define BOOT_FN 0x7100001000ull
static u64 boot_calls, boot_memory, boot_size;
u64 kernel_find_symbol_exact(const char* name) {
    return strcmp(name, "_ZN2nn2gs3sdk18BootGraphicsSystemEPvm") ? 0 : BOOT_FN;
}
void hook_guest_call(CPU* c, u64 fn, u64 a0, u64 a1, u64 a2, u64 a3) {
    (void)c;
    assert(fn == BOOT_FN && a2 == 0 && a3 == 0);
    boot_calls++;
    boot_memory = a0;
    boot_size = a1;
}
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
    assert(boot_calls == 0); /* a rejected pool boots nothing */
    nv_graphics_memory_info(&cpu, 128);
    for (unsigned i = 128; i < 192; i++) assert(memory[i] == 0);
    assert(memory[127] == 0x5a && memory[192] == 0x5a);
    assert(boot_calls == 0); /* a rejected pool boots nothing */
    nv_initialize_graphics(&cpu, 0x80000000, 0x400000);
    assert(boot_calls == 1 && boot_memory == 0x80000000 && boot_size == 0x400000);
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
    assert(boot_calls == 1); /* the later initialize/finalize cycles boot the gs library no second time */
    return 0;
}
