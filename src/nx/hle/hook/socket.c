/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* nn::socket's client sessions (hooks.hook's socket family). A Switch 2 title built with SDK 21.4.4 starts the socket
   library with its default configuration, which asks CreateClientServiceByHipc for one bsd session. The game's gRPC
   thread then polls its wake-up descriptor with no timeout, and that call keeps the only session. Every other socket
   call of the game (the one that would wake the poll included) waits for a free session, so the game never opens a
   connection. The handler asks for three sessions, which is the count the Eglantine patch LINKSOL_SOCKET_SESSIONS gives.
   The function's own code then runs with that count */
#include "nx/hle/hook/hook.h"
#include "hle/hook/hooks.hook.h"
#include "nx/hle/kernel/kernel.h"
#include "nx/runtime/platform/log.h"

#define SOCKET_CREATE_SERVICE "_ZN2nn6socket6detail25CreateClientServiceByHipcEiPKc"
#define SOCKET_SESSIONS 3

void socket_session_count(CPU* c, i32 count, u64 name) {
    u64 own_at = kernel_find_symbol_exact(SOCKET_CREATE_SERVICE);
    GuestFn own = hook_original(own_at);
    (void)name;
    if (!own) fatal("nn::socket: %s at %llx has no code of its own to run", SOCKET_CREATE_SERVICE, (unsigned long long)own_at);
    if (count < SOCKET_SESSIONS) c->x[0] = SOCKET_SESSIONS;
    own(c, own_at);
}
