/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors
   Native pool/allocator lifecycle adapted from nxnative dm/gfx/hle_nv.c (MIT),
   Copyright (c) 2026 seedds. */
/* The host NVN backend owns its Vulkan resources. SDK 21's nv bootstrap instead starts
   the console graphics service, which is a different backend. Keep the application-facing
   pool, allocator and lifecycle queries together; callers never receive fictitious GPU handles.
   These hooks are limited to the measured SDK 21.4.4 signatures and MemoryInfo's 0x40 bytes. */
#include "nx/hle/hle.h"
#include "hle/hook/hooks.hook.h"
#include "nx/hle/hook/hook.h"
#include "nx/hle/kernel/kernel.h"
#include "nx/runtime/platform/log.h"

static void allocator(u64 out[4], u64 alloc, u64 free_fn, u64 realloc_fn, u64 user) {
    out[0] = alloc;
    out[1] = free_fn;
    out[2] = realloc_fn;
    out[3] = user;
}
void nv_set_allocator(CPU* c, u64 alloc, u64 free_fn, u64 realloc_fn, u64 user) {
    (void)c;
    allocator(g_hle.hook.nv_allocator, alloc, free_fn, realloc_fn, user);
}
void nv_set_devtools_allocator(CPU* c, u64 alloc, u64 free_fn, u64 realloc_fn, u64 user) {
    (void)c;
    allocator(g_hle.hook.nv_devtools_allocator, alloc, free_fn, realloc_fn, user);
}
static void get_allocator(CPU* c, const u64 in[4], u64 alloc, u64 free_fn, u64 realloc_fn, u64 user) {
    snx_st_le64(hook_host(c, alloc), in[0]);
    snx_st_le64(hook_host(c, free_fn), in[1]);
    snx_st_le64(hook_host(c, realloc_fn), in[2]);
    snx_st_le64(hook_host(c, user), in[3]);
}
void nv_get_allocator(CPU* c, u64 alloc, u64 free_fn, u64 realloc_fn, u64 user) {
    get_allocator(c, g_hle.hook.nv_allocator, alloc, free_fn, realloc_fn, user);
}
void nv_get_devtools_allocator(CPU* c, u64 alloc, u64 free_fn, u64 realloc_fn, u64 user) {
    get_allocator(c, g_hle.hook.nv_devtools_allocator, alloc, free_fn, realloc_fn, user);
}
void nv_initialize_graphics(CPU* c, u64 memory, u64 size) {
    (void)c;
    if (g_hle.hook.nv_initialized) fatal("nv::InitializeGraphics: already initialized");
    /* SDK 21's remote graphics path accepts (null, 0): there is no local
       driver pool. Native NVN also owns its resources outside this pool.
       An explicitly supplied local pool still follows the SDK's checks. */
    if ((memory || size) && (!memory || size < 0x8000 || ((memory | size) & 0xfff) || memory + size < memory))
        fatal("nv::InitializeGraphics: invalid pool %llx + %llx", (unsigned long long)memory,
              (unsigned long long)size);
    g_hle.hook.nv_memory = memory;
    g_hle.hook.nv_size = size;
    g_hle.hook.nv_initialized = 1;
    LOG("nv: native graphics initialized, guest pool %llx + %llx (host NVN owns GPU resources)\n",
        (unsigned long long)memory, (unsigned long long)size);
    /* The function this handler replaces does one more thing than the native backend needs: SDK 21's
       nv::InitializeGraphics is a check (remote memory at least 0x8000 bytes, page aligned) and then a tail call to
       nn::gs::sdk::BootGraphicsSystem with the same arguments, since nn::gs::sdk::CanBootWithRemoteMemory answers 1.
       A game's codec video (its movies) needs that boot: it starts the gsv user session, which nn::gsv::GetUserSession
       must answer, and it initializes the SDK's syncpoint library through nn::syncpt::sdk::InitializeEx with the cache
       region in the SDK's own memory, which also binds that cache to gsv (BindSyncpointMemory). The library's
       nn::syncpt::sdk::TryWaitSyncPoint then reads the counters from the bound cache; a library initialized without
       that region (nn::syncpt::sdk::Initialize) has no cache to read, so its first fence check on a movie frame
       answers "not reached" and the movie's event callback asserts. The gsv service is this runtime's, so its boot
       runs as on the console; the game's NNVN resources stay with the native backend */
    {
        u64 boot = kernel_find_symbol_exact("_ZN2nn2gs3sdk18BootGraphicsSystemEPvm");
        if (!boot)
            WARN("gs: the game exports no nn::gs::sdk::BootGraphicsSystem, so a movie will find no decoder session\n");
        else {
            hook_guest_call(c, boot, memory, size, 0, 0);
            LOG("gs: the SDK's graphics system is booted, with the gsv session and the syncpoint cache it binds\n");
        }
    }
}
void nv_finalize_graphics(CPU* c) {
    (void)c;
    g_hle.hook.nv_initialized = 0;
    g_hle.hook.nv_memory = g_hle.hook.nv_size = 0;
}
void nv_init_check(CPU* c) {
    (void)c;
    if (!g_hle.hook.nv_initialized) fatal("nv::InitCheck: graphics not initialized");
}
void nv_graphics_system_check(CPU* c, u64 caller, u64 length) {
    (void)caller;
    (void)length;
    /* InitializeGraphics boots the console's gs backend and sets its SDK flag.
       With the native backend substituted, check its lifecycle record instead
       of reading that never-written flag or changing SDK private globals. */
    nv_init_check(c);
}
void nv_graphics_memory_info(CPU* c, u64 out) {
    u8* bytes = hook_host(c, out);
    memset(bytes, 0, 0x40);
    if (g_hle.hook.nv_initialized) {
        snx_st_le64(bytes, g_hle.hook.nv_size);
        snx_st_le64(bytes + 16, g_hle.hook.nv_size);
    }
}
void nv_dump_graphics_memory_info(CPU* c) {
    (void)c;
    LOG("nv: guest graphics pool %llu bytes, host NVN allocations accounted separately\n",
        (unsigned long long)g_hle.hook.nv_size);
}
