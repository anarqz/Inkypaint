/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* LinkSol, the community's replacement for the console's servers (a SwitchNet server), as inkypaint's services reach
   it (linksol.c). With linksol=1 in the .ini, a user name (linksol_user) and its password, the game's lookups of the
   console's server names answer with the server's address, the guest's TLS trusts the server's CA, the account
   service hands the game the id token the server signed, and the friend service shows the account's friends. Off,
   nothing here does anything and every service answers as it did. The state is g_hle.linksol (HleLinkSol, in network.h) */
#ifndef SNX_HLE_LINKSOL_H
#define SNX_HLE_LINKSOL_H
#include <stddef.h>
#include <stdint.h>

/* at startup, after the users: the settings, the password (the launcher's on stdin, else users/online.ini's), and a
   first sign-in in the background so the game's first ask finds a token */
void linksol_init(void);
int linksol_on(void);

/* ---- names (dns.c, ssl.c) */
/* 1 and the IPv4 address a lookup of host answers with, when host is one of the console's server domains; 0
   otherwise */
int linksol_redirect(const char* host, uint8_t ip[4]);
/* 1 when name is one of the console's server domains, the names linksol_redirect answers */
int linksol_console_host(const char* name);
/* 1 and the console's server name last answered with ip, for a TLS connection the game names by its address */
int linksol_host_for(const uint8_t ip[4], char* host, size_t size);
/* 1 when a TLS hello to host on LinkSol leaves the server name out (NPLN on the public server) */
int linksol_unnamed(const char* host);
/* after a TLS handshake that conn_prepare sent to LinkSol: one log line (the console's host, the peer, the server
   name and ALPN offered, the result), and a warning that says in plain words why a failure happened. sock_err is the
   stack's error (SNX_E*) under the handshake, SNX_ETIMEDOUT for a timeout, 0 for none */
struct ssl_st;
struct SnxSocket;
void linksol_tls_note(struct ssl_st* ssl, struct SnxSocket* s, int ok, int sock_err);
/* the SwitchNet Local CA, the server's certificates' issuer: DER, or NULL (with *size 0) when LinkSol is off */
const unsigned char* linksol_ca(size_t* size);

/* ---- the account (acc.c) */
/* signs in when there is no id token or it is about to expire, waiting for it: 0, or -1 with why logged */
int linksol_sign_in(void);
/* the id token, into out (size bytes, with its NUL): its length, 0 without one */
size_t linksol_id_token(char* out, size_t size);
/* the signed-in account's network service account id (the token's subject), 0 without one */
uint64_t linksol_account_id(void);

/* ---- BCAT delivery data (news and schedules): safe local cache paths, and a verified API sync. */
char* linksol_bcat_path(const char* directory, const char* file); /* caller frees, NULL for unsafe names */
int linksol_bcat_sync(const char* directory); /* NULL syncs all directories; -1 keeps the old cache on failure */

/* ---- friends (friends.c) */
typedef struct LinkSolFriend LinkSolFriend;
/* the cached friend list, refreshed in the background when stale: up to max into out, the count returned. wait_ms > 0
   waits that long for the session's first fetch, once a session: a game that asks once, early, keeps what it got */
uint32_t linksol_friends(LinkSolFriend* out, uint32_t max, int wait_ms);
/* the profile picture (a JPEG) of friend nsa_id: its size, copied into out when it fits, 0 for none. Waits up to
   wait_ms for a first download */
uint32_t linksol_friend_image(uint64_t nsa_id, void* out, uint32_t size, int wait_ms);
/* this player's presence: nn::friends' status (0 offline, 1 online, 2 online play), the title, and the game's
   key-value blob (0xC0 bytes), sent in the background, again whenever it changes and every minute */
void linksol_presence(uint32_t status, uint64_t title_id, const uint8_t* field, size_t field_size);
#endif
