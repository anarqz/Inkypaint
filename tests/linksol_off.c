/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* linksol.h with LinkSol off, for the service tests that build acc.c, dns.c or ssl.c without linksol.c: every service then
   answers as it does offline */
#include "nx/hle/services/network/linksol.h"

void linksol_init(void) {}
int linksol_on(void) { return 0; }
int linksol_redirect(const char* host, uint8_t ip[4]) {
    (void)host, (void)ip;
    return 0;
}
int linksol_console_host(const char* name) {
    (void)name;
    return 0;
}
int linksol_host_for(const uint8_t ip[4], char* host, size_t size) {
    (void)ip, (void)host, (void)size;
    return 0;
}
int linksol_unnamed(const char* host) {
    (void)host;
    return 0;
}
void linksol_tls_note(struct ssl_st* ssl, struct SnxSocket* s, int ok, int sock_err) {
    (void)ssl, (void)s, (void)ok, (void)sock_err;
}
const unsigned char* linksol_ca(size_t* size) {
    *size = 0;
    return NULL;
}
int linksol_sign_in(void) { return -1; }
size_t linksol_id_token(char* out, size_t size) {
    if (size) out[0] = 0;
    return 0;
}
uint64_t linksol_account_id(void) { return 0; }

char* linksol_bcat_path(const char* directory, const char* file) { (void)directory, (void)file; return NULL; }
int linksol_bcat_sync(const char* directory) { (void)directory; return 0; }
