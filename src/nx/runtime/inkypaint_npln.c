/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* Splatoon 3 12.0.1 (and 11.3.0, at the same addresses): NPLN (gRPC over HTTP/2) does not use nn::ssl. gRPC C-core in main has its own OpenSSL, so
   ssl.c never sees these connections, and its linksol_unnamed rule did not reach them. A VPN that routes by the server
   name of the TLS hello (Xray, v2rayN and sing-box with sniffing and a destination override) then took NPLN's
   connections to the console's servers in place of LinkSol.

   0x815e510 is tsi_ssl_client_handshaker_factory_create_handshaker: (x0 the SSL_CTX, w1 1, x2 the server name or
   NULL, x3 the factory, x4 the handshaker out). With a name, it calls SSL_ctrl(ssl, 55 SSL_CTRL_SET_TLSEXT_HOSTNAME,
   0, name) at 0x815e598 and looks up a cached session with SSL_get_servername. With NULL (cbz x22 at 0x815e594) it
   skips both. gRPC checks the peer's certificate against its target name in another place
   (tsi_ssl_peer_matches_name, 0x815ef50), so that check stays. LinkSol's default certificate names the NPLN hosts. */
#include "nx/runtime/inkypaint_npln.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/runtime/loader.h"
#include "nx/runtime/guest_jit.h"
#include "nx/runtime/platform/log.h"
#include "nx/hle/hle.h"
#include "nx/hle/services/network/linksol.h"
#include "nx/memory/mem.h"
#include "nx/runtime/platform/overlay.h"

#include <string.h>

#define CREATE_HANDSHAKER 0x815e510ull
#define CREATE_WORD       0xd10143ffu /* sub sp, sp, #0x50 */
#define NAME_TEST         0x815e594ull
#define NAME_TEST_WORD    0xb40000f6u /* cbz x22, 0x815e5b0 */

static GuestFn create_original;

static void create_handshaker(CPU* c, u64 entry) {
    u64 a = c->x[2];
    if (a) {
        char name[256];
        size_t i = 0;
        for (; i + 1 < sizeof name; i++)
            if ((name[i] = (char)*GP(a + i)) == 0) break;
        name[i] = 0;
        if (linksol_unnamed(name)) {
            static int logged;
            if (!logged) {
                logged = 1;
                LOG("LinkSol: NPLN's TLS hello names no server (%s), so a VPN that routes by the name keeps LinkSol\n",
                    name);
            }
            c->x[2] = 0;
        }
    }
    create_original(c, entry);
}

/* another update's main: the hooks below check their own code and stand down, and LinkSol serves 12.0.1 alone, so
   the player hears it from the log and the overlay */
static void version_check(void) {
    static const u8 want[] = INKYPAINT_MAIN_BUILD_ID;
    for (u32 i = 0; i < g_mod->nmods; i++) {
        const SnxModInfo* m = &g_mod->mods[i];
        if (strcmp(m->name, "main") || !memcmp(m->build_id, want, sizeof want)) continue;
        WARN("inkypaint: this is not Splatoon 3 " INKYPAINT_UPDATE_NAME ". LinkSol is for " INKYPAINT_UPDATE_NAME
             " only, and this version might not work as expected\n");
        /* OVERLAY_COLS_MAX (72) characters at most */
        overlay_notice("LinkSol is for " INKYPAINT_UPDATE_NAME " only. This game version might not work as expected.");
    }
}

void inkypaint_npln_init(void) {
    if (inkypaint_any_title() || g_hle.kernel.title_id != INKYPAINT_TITLE_ID)
        return;
    version_check();
    if (CREATE_HANDSHAKER < g_code_lo || NAME_TEST >= g_code_hi || gr32(CREATE_HANDSHAKER) != CREATE_WORD ||
        gr32(NAME_TEST) != NAME_TEST_WORD) {
        WARN("npln: the TLS hook does not match this executable\n");
        return;
    }
    /* as inkypaint_mouselook.c: retire the AOT body so every call enters the wrapper, before any guest thread runs */
    jit_code_changed(CREATE_HANDSHAKER, 4);
    create_original = jit_wait(CREATE_HANDSHAKER);
    if (!create_original) {
        WARN("npln: could not compile the TLS hook\n");
        return;
    }
    g_disp[(CREATE_HANDSHAKER - g_code_lo) / 4] = create_handshaker;
}
