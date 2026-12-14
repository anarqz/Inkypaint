/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors
   Ported from LinkSol-Citrosis (LinkSol-Network), files of the citron Emulator Project (GPL-2.0-or-later):
     src/core/hle/service/acc/switchnet_account.cpp, the sign-in and its tokens
     src/core/hle/service/friend/linksol_friends.cpp, the friend list, pictures and presence
     src/core/hle/service/sockets/private_server.cpp, which names go to the server
     src/core/hle/service/ssl/switchnet_ca.h, the SwitchNet Local CA
     SPDX-FileCopyrightText: Copyright 2026 citron Emulator Project
   LinkSol (linksol.h). Its server is dialled at its address and named by the console's host it stands in for: SwitchNet's
   edge routes on the TLS server name and the Host header. Every request is a connection of its own (Connection:
   close). Default account requests use public HTTPS. Other requests use the SwitchNet Local CA. Nothing is sent to a
   server whose certificate doesn't check out. The password never reaches the log.

   Work the game shouldn't wait for (the friend list, pictures, the presence) is the worker's, one thread started at
   the first need, which sleeps on g_hle.linksol.cv. A sign-in is the caller's: the account service waits for its token,
   and linksol_init starts the first one on the worker so the game's first ask finds one */
#include "nx/hle/services/network/linksol.h"
#include "nx/hle/services/network/network.h"
#include "nx/hle/hle.h"
#include "common/network/cacert.h"
#include "common/platform/file.h"
#include "common/third_party/cjson/cJSON.h"
#include "common/utilities/ini_lines.h"
#include "common/utilities/users.h"
#include <ctype.h>
#include <stdio.h>
#include <time.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <winsock2.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <strings.h>
#include <sys/socket.h>
#endif
#ifdef __APPLE__
#include <libproc.h>
#endif
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#define LINKSOL_DEFAULT_SERVER   "login.doughston.dev"
#define LINKSOL_LEGACY_SERVER    "89.168.58.206"
#define LINKSOL_DEFAULT_NAT      "145.241.167.178"
/* the host a console signs in on (BAAS): /login and the emulator API are served there */
#define LINKSOL_BAAS_HOST        "e0d67c509fb203858ebcb2fe3f88c2aa.baas.nintendo.com"
#define LINKSOL_TIMEOUT_S        10
#define LINKSOL_RESPONSE_MAX     (8u << 20)
#define LINKSOL_EXPIRY_MARGIN_S  300                     /* a token is renewed this long before it expires */
#define LINKSOL_RETRY_NS         (30ull * 1000000000ull) /* after a refused sign-in: the server limits them */
#define LINKSOL_REFRESH_NS       (20ull * 1000000000ull) /* a friend coming online shows this soon */
#define LINKSOL_PRESENCE_MIN_NS  (3ull * 1000000000ull)  /* however often the game sets it */
#define LINKSOL_PRESENCE_KEEP_NS (60ull * 1000000000ull) /* the server drops a presence after minutes without one */
#define LINKSOL_ONLINE_FILE      "online.ini"
#define LINKSOL_DEV_FILE         "linksol-dev.ini" /* a dev server's machine account, in the users folder */
#define LINKSOL_DEV_SERVER       "127.0.0.1"     /* scripts/dev-server.sh's edge */
#define LINKSOL_DEV_NAT          "127.0.0.2"     /* and its NAT check's second address */

/* The public certificate of the SwitchNet Local CA, the one switchnet-nro installs on a console, which signs a
   SwitchNet server's certificates for the console's server names. A certificate, not a key: it grants nothing on its
   own */
static const char linksol_ca_pem[] = "-----BEGIN CERTIFICATE-----\n"
                                   "MIIFUzCCAzugAwIBAgIUKALTNIY52NJHmZslx9FR6x3uCJQwDQYJKoZIhvcNAQEL\n"
                                   "BQAwMTEbMBkGA1UEAwwSU3dpdGNoTmV0IExvY2FsIENBMRIwEAYDVQQKDAlTd2l0\n"
                                   "Y2hOZXQwHhcNMjYwODI5MTYxOTAyWhcNMzYwODI2MTYxOTAyWjAxMRswGQYDVQQD\n"
                                   "DBJTd2l0Y2hOZXQgTG9jYWwgQ0ExEjAQBgNVBAoMCVN3aXRjaE5ldDCCAiIwDQYJ\n"
                                   "KoZIhvcNAQEBBQADggIPADCCAgoCggIBAKxiGpG1hj2ntGoulDQ0MKcxPHdfZIbQ\n"
                                   "u2JWvlJ3lJBT3bmxM6QfbJoSUp1q+PfYP8p/LDN6+otF1wDN+OKavnMVcbOLzdAL\n"
                                   "WMCkBq2w4rXfHVtR4qle3k3Av+2MvT5amUXh21lzpqRjf3CJ0jO3F2+ZAGvnf5cM\n"
                                   "jG4LOu1zaGoSHnUBCtFJlo04Nr/KKDQDr3NV+vE0Rmg4fCZ2WzM3jDx3HJJnovw+\n"
                                   "tA+06yqF0qrYcbuo3Xp7b8NDVv6oygw/l/ndwRMX7RIonFxc0KxRGNRHhjGhZG46\n"
                                   "Evw/tiz3FRCUO6kbYB7cfGz6WqoHiwbdlYmwHzFmEO+wUbgyPFaHpEj2RlP0Q58n\n"
                                   "3ZcgWYVWE0JVPbbIhyIBvG0KTPGz03pzKxqM56qz5po/+BXi1Lv75QAjLe/uBIEC\n"
                                   "Kj4ET51jy1gPw3IBWp50udftbKZaHbKzlbEvop89qL5YLyItVhq2FRV7fHaft3X4\n"
                                   "B6MoN0Z0IZmLt2pMo1iHOWcoEoii94VryS0BQi+2yvg1DaCpNI2+Kfo28qjqZMQM\n"
                                   "zJDmqQH1ceXxUNWAmwjOAJhRrDrf9G0aifUodGZeTyklNdNPyV++nIi9i47R4BQs\n"
                                   "GCH4+g5cpAicHX/a0GKyon5k1vhNsv1bvG1VdWPHr+DoTQUYWxKoO2POsygJoX3t\n"
                                   "pwpaiumgfpQRAgMBAAGjYzBhMB0GA1UdDgQWBBQcDW/S/H3CGXan5U5WMz82ZLf8\n"
                                   "sjAfBgNVHSMEGDAWgBQcDW/S/H3CGXan5U5WMz82ZLf8sjAPBgNVHRMBAf8EBTAD\n"
                                   "AQH/MA4GA1UdDwEB/wQEAwIBBjANBgkqhkiG9w0BAQsFAAOCAgEAkNDRdkiLNya/\n"
                                   "G4hXy9+wzup/LEnOY/ixInrqX8O2wP/N1iq1dTuhv0gZkGfk1VxIKa6nxyyjJksk\n"
                                   "pREcH3ZHNAGaoW/d0D33NjlE8PwzzGAcegF6Lk7Vo+ByEazdfOUvp62GOCqvCzHd\n"
                                   "bOyFQ4kzcaDU5Ou0zd9j75T1ornkCZWUA0GzWLHyi2hpLgA901jeii7AqmTdP4TD\n"
                                   "dO98cSJEbMoFY7Mvr5DI1/2FuGdpace23I2HXRy9LuXm4XLBNqAcj4ta3Ua1esV6\n"
                                   "TUzvTeewq33K4cAdjii2Lo5M9KktB36tpy2p7RlbkSK391fkaz07hhIRAV+SYyYu\n"
                                   "apyK2em6ZvYiCW2b5GcAELmkes/lks5sJQXq+uXOnS82/gVYlohCU4CZn3upC2La\n"
                                   "+k8Pu68fszaPXjLd+WeH1m4KxIvfXtMFzPehpUjSeoVNzufwiDMcvY+AE3q2mnmW\n"
                                   "bt8nn9Itds8E92RvBNgnZEjC7FLlOxrXbXk4j7IL4ISTeKx0BKBhhtCOJ2flxT6F\n"
                                   "ah61nwBiiyTFcJ2Z0H4YvaEjiBklPc5Jpat5q8ClFJ2WBfmpSNYjTNCTGlTm7TKt\n"
                                   "h2icuQYxjWBevUqrpjVZiRlJTuAZEpuXohi9M9gglFTiAbtr0+QeEGAxnlXBhYZi\n"
                                   "qLd+MwP25gjGF4afbc5D5HEhRO145t4=\n"
                                   "-----END CERTIFICATE-----\n";

/* The domains of the console's servers: SwitchNet's own list (internal/nintendo/hosts.go), so a console behind
   SwitchNet's resolver and this one agree on which names are the server's. Every name under them goes to the server,
   the ones it doesn't serve too: those then fail there rather than reach the console's own */
static const char* const linksol_domains[] = {
    "nintendo.com",        "nintendo.net",          "nintendo.jp",       "nintendo.co.jp", "nintendo.co.uk",
    "nintendo-europe.com", "nintendowifi.net",      "nintendo.es",       "nintendo.co.kr", "nintendo.tw",
    "nintendo.com.hk",     "nintendo.com.au",       "nintendo.co.nz",    "nintendo.at",    "nintendo.be",
    "nintendods.cz",       "nintendo.dk",           "nintendo.de",       "nintendo.fi",    "nintendo.fr",
    "nintendo.gr",         "nintendo.hu",           "nintendo.it",       "nintendo.nl",    "nintendo.no",
    "nintendo.pt",         "nintendo.ru",           "nintendo.co.za",    "nintendo.se",    "nintendo.ch",
    "nintendoswitch.com",  "nintendoswitch.com.cn", "nintendoswitch.cn",
};

static void worker_start(void);

/* ============================================================ setup */
int linksol_on(void) { return g_hle.linksol.on; }

/* host or host:port into host and the port (dflt without one): 0, or -1 */
static int split_server(const char* text, char* host, size_t size, u16* port, u16 dflt) {
    const char* colon = strrchr(text, ':');
    size_t n = colon ? (size_t)(colon - text) : strlen(text);
    *port = dflt;
    if (!n || n >= size || (colon && strchr(text, ':') != colon)) return -1;
    memcpy(host, text, n);
    host[n] = 0;
    if (colon) {
        char* end;
        unsigned long p = strtoul(colon + 1, &end, 10);
        if (!colon[1] || *end || !p || p > 65535) return -1;
        *port = (u16)p;
    }
    return 0;
}
/* host's IPv4 address, a number or a name the host's resolver knows: 0, or -1 */
static int address_of(const char* host, u8 ip[4]) {
    SnxAddrInfo hints = {0, SNX_AF_INET, SNX_SOCK_STREAM, 0, {0}, NULL, NULL}, *list = NULL;
    if (snx_net_parse_ipv4(host, ip)) return 0;
    if (snx_net_getaddrinfo(host, NULL, &hints, &list) || !list) return -1;
    memcpy(ip, list->addr.addr, 4);
    snx_net_freeaddrinfo(list);
    return 0;
}

/* online.ini's linksol_password in the users folder, into g_hle.linksol.password; the file holds secrets, so one other
   users of this machine can read is refused (room.c reads its room_password the same way) */
static void password_from_file(void) {
    char *dir = snx_users_dir(g_exedir[0] ? g_exedir : "."), *path = dir ? snx_path_join(dir, LINKSOL_ONLINE_FILE) : NULL;
    char *text = NULL, *key, *value;
    size_t length;
    SnxIni ini;
    if (!path || !snx_is_file(path)) goto done;
#ifndef _WIN32
    {
        struct stat st;
        if (stat(path, &st) || (st.st_mode & 077)) {
            WARN("LinkSol: %s can be read by other users of this machine, so its password isn't used: chmod 600 it\n",
                 path);
            goto done;
        }
    }
#endif
    text = (char*)snx_read_file(path, &length);
    if (!text) goto done;
    snx_ini_start(&ini, text);
    while (snx_ini_next(&ini, &key, &value))
        if (!ini.section[0] && !strcmp(key, "linksol_password") && strlen(value) < sizeof g_hle.linksol.password)
            strcpy(g_hle.linksol.password, value);
done:
    free(text);
    free(path);
    free(dir);
}
/* the launcher's: INKYPAINT_LINKSOL_STDIN=1 says the password is the first line on stdin, which it then closes. The
   variable goes, so a process the game starts doesn't wait on a stdin with nothing more */
static void password_from_launcher(void) {
    char line[sizeof g_hle.linksol.password + 2];
    const char* flag = getenv("INKYPAINT_LINKSOL_STDIN");
    size_t n;
    if (!flag || strcmp(flag, "1")) return;
#ifdef _WIN32
    _putenv("INKYPAINT_LINKSOL_STDIN=");
#else
    unsetenv("INKYPAINT_LINKSOL_STDIN");
#endif
    if (!fgets(line, sizeof line, stdin)) return;
    n = strlen(line);
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    if (n < sizeof g_hle.linksol.password) memcpy(g_hle.linksol.password, line, n + 1);
    OPENSSL_cleanse(line, sizeof line);
}

/* The machine's account on a dev server, into g_hle.linksol's user and password: users/linksol-dev.ini, made with a
   random name and password the first time. The dev server makes the account at the first sign-in with them
   (baas.dev_machine_accounts), so every machine is a player of its own, with no bot or website step. The file holds
   the password, so it is made 0600 and one other users can read is refused: 0, or -1 */
static int dev_account(void) {
    HleLinkSol* g = &g_hle.linksol;
    char *dir = snx_users_dir(g_exedir[0] ? g_exedir : "."), *path = dir ? snx_path_join(dir, LINKSOL_DEV_FILE) : NULL;
    char *text = NULL, *key, *value;
    size_t length;
    SnxIni ini;
    int rc = -1;
    if (!path) goto done;
    if (!snx_is_file(path)) {
        unsigned char raw[22];
        char id[13], secret[33], *made;
        int i;
        if (RAND_bytes(raw, sizeof raw) != 1) goto done;
        for (i = 0; i < 6; i++) snprintf(id + 2 * i, 3, "%02x", raw[i]);
        for (i = 0; i < 16; i++) snprintf(secret + 2 * i, 3, "%02x", raw[6 + i]);
        OPENSSL_cleanse(raw, sizeof raw);
        made = snx_format("; This machine's account on a LinkSol dev server (linksol_dev=1), made by the runtime.\n"
                          "; Delete the file for a new account.\nuser=dev.%s\npassword=%s\n",
                          id, secret);
        OPENSSL_cleanse(secret, sizeof secret);
#ifndef _WIN32
        {
            mode_t mask = umask(077); /* never readable by others, not even until the chmod */
            int failed = !made || snx_mkdirs(dir) || snx_write_file(path, made, strlen(made));
            umask(mask);
            if (failed && made) {
                OPENSSL_cleanse(made, strlen(made));
                free(made);
                made = NULL;
            }
        }
        if (!made) {
            WARN("LinkSol: %s could not be written: no dev server account\n", path);
            goto done;
        }
#else
        if (!made || snx_mkdirs(dir) || snx_write_file(path, made, strlen(made))) {
            if (made) OPENSSL_cleanse(made, strlen(made));
            free(made);
            WARN("LinkSol: %s could not be written: no dev server account\n", path);
            goto done;
        }
#endif
        OPENSSL_cleanse(made, strlen(made));
        free(made);
#ifndef _WIN32
        chmod(path, 0600);
#endif
    }
#ifndef _WIN32
    {
        struct stat st;
        if (stat(path, &st) || (st.st_mode & 077)) {
            WARN("LinkSol: %s can be read by other users of this machine, so it isn't used: chmod 600 it\n", path);
            goto done;
        }
    }
#endif
    text = (char*)snx_read_file(path, &length);
    if (!text) goto done;
    snx_ini_start(&ini, text);
    while (snx_ini_next(&ini, &key, &value)) {
        if (ini.section[0]) continue;
        if (!strcmp(key, "user") && strlen(value) < sizeof g->user) strcpy(g->user, value);
        if (!strcmp(key, "password") && strlen(value) < sizeof g->password) strcpy(g->password, value);
    }
    rc = g->user[0] && g->password[0] ? 0 : -1;
    if (rc) WARN("LinkSol: %s has no user and password: delete it for a new account\n", path);
done:
    if (text) OPENSSL_cleanse(text, strlen(text));
    free(text);
    free(path);
    free(dir);
    return rc;
}
/* linksol_ca_file's first certificate, or the SwitchNet Local CA's without one: NULL when it can't be read */
static X509* read_ca(void) {
    BIO* bio;
    X509* ca;
    if (g_settings.link_sol_dev_server) {
        if (!g_settings.link_sol_dev_server_ca[0]) {
            WARN("LinkSol: linksol_dev=1 needs linksol_ca_file, the dev server's CA (scripts/dev-server.sh env): no "
                 "online play\n");
            return NULL;
        }
        bio = BIO_new_file(g_settings.link_sol_dev_server_ca, "r");
        ca = bio ? PEM_read_bio_X509(bio, NULL, NULL, NULL) : NULL;
        if (!ca) WARN("LinkSol: linksol_ca_file=%s is no PEM certificate: no online play\n", g_settings.link_sol_dev_server_ca);
    } else {
        bio = BIO_new_mem_buf(linksol_ca_pem, (int)sizeof linksol_ca_pem - 1);
        ca = bio ? PEM_read_bio_X509(bio, NULL, NULL, NULL) : NULL;
    }
    BIO_free(bio);
    ERR_clear_error();
    return ca;
}

void linksol_init(void) {
    HleLinkSol* g = &g_hle.linksol;
    const char* nat = g_settings.link_sol_nat_address;
    const char* server = g_settings.link_sol_server;
    X509* ca;
    if (!g_settings.link_sol) return;
    pc_init(&g->cv); /* used only while LinkSol is on */
    password_from_launcher(); /* read even for a dev server, so the launcher's stdin is never left waiting */
    if (!g_settings.network || g_settings.airplane_mode) {
        WARN("LinkSol is on, but the game is offline (network=0 or airplane mode): no online play\n");
        return;
    }
    if (g_settings.link_sol_dev_server) {
        /* the machine's own account, never the LinkSol one the launcher holds */
        OPENSSL_cleanse(g->password, sizeof g->password);
        if (dev_account()) return;
        if (!server[0] || !strcasecmp(server, LINKSOL_DEFAULT_SERVER) || !strcmp(server, LINKSOL_LEGACY_SERVER))
            server = LINKSOL_DEV_SERVER;
        if (!nat[0] && !strcmp(server, LINKSOL_DEV_SERVER)) nat = LINKSOL_DEV_NAT;
    } else {
        if (!g->password[0]) password_from_file();
        snprintf(g->user, sizeof g->user, "%s", g_settings.link_sol_user);
    }
    if (!g->user[0] || !g->password[0]) {
        WARN("LinkSol is on, but it has no %s: sign in from the launcher's Online page (or set linksol_user, and "
             "linksol_password in users/online.ini)\n",
             g->user[0] ? "password" : "user name");
        return;
    }
    if (split_server(server, g->server, sizeof g->server, &g->port, 443)) {
        WARN("LinkSol: invalid linksol_server=%s: no online play\n", server);
        return;
    }
    if (g->port == 443 && !strcmp(g->server, LINKSOL_LEGACY_SERVER))
        snprintf(g->server, sizeof g->server, "%s", LINKSOL_DEFAULT_SERVER);
    if (address_of(g->server, g->ip)) {
        WARN("LinkSol: linksol_server=%s is no host or host:port this computer can resolve: no online play\n",
             server);
        return;
    }
    if (!nat[0] && g->port == 443 && !strcasecmp(g->server, LINKSOL_DEFAULT_SERVER)) nat = LINKSOL_DEFAULT_NAT;
    memcpy(g->ip2, g->ip, 4);
    if (nat[0] && address_of(nat, g->ip2))
        WARN("LinkSol: linksol_nat_address=%s can't be resolved: Pia's NAT check goes to the server, and won't finish\n",
             nat);
    /* the CA, as DER for the ssl service's certificate list: the game's own TLS trusts it too, so a dev server's
       has to replace it here, not only in this file's requests */
    ca = read_ca();
    if (!ca && g_settings.link_sol_dev_server) return;
    if (ca) {
        int n = i2d_X509(ca, NULL);
        unsigned char* p = g->ca;
        if (n > 0 && (size_t)n <= sizeof g->ca && i2d_X509(ca, &p) == n) g->ca_size = (size_t)n;
    }
    X509_free(ca);
    ERR_clear_error();
    if (!g->ca_size && g_settings.link_sol_dev_server) {
        WARN("LinkSol: linksol_ca_file=%s is larger than %u bytes: no online play\n", g_settings.link_sol_dev_server_ca,
             (unsigned)sizeof g->ca);
        return;
    }
    if (!g->ca_size) fatal("LinkSol: the SwitchNet Local CA can't be read\n");
    g->on = 1;
    LOG("LinkSol: on, server %u.%u.%u.%u:%u, NAT check at %u.%u.%u.%u, user %s\n", g->ip[0], g->ip[1], g->ip[2],
        g->ip[3], g->port, g->ip2[0], g->ip2[1], g->ip2[2], g->ip2[3], g->user);
    worker_start(); /* its first job is the sign-in */
}

/* ============================================================ names */
static int is_console_host(const char* name) {
    size_t n = strlen(name), i;
    while (n && name[n - 1] == '.') n--;
    for (i = 0; i < sizeof linksol_domains / sizeof linksol_domains[0]; i++) {
        size_t k = strlen(linksol_domains[i]);
        if (n >= k && !strncasecmp(name + n - k, linksol_domains[i], k) && (n == k || name[n - k - 1] == '.')) return 1;
    }
    return 0;
}
int linksol_console_host(const char* name) { return is_console_host(name); }
int linksol_redirect(const char* host, uint8_t ip[4]) {
    HleLinkSol* g = &g_hle.linksol;
    int second;
    if (!g->on || !is_console_host(host)) return 0;
    /* Pia probes nncs1 and nncs2 as two servers, and one NAT check message must come back from another address:
       from the same one the console takes it for a duplicate, and matchmaking finds matches that never start */
    second = !strncasecmp(host, "nncs2", 5);
    memcpy(ip, second ? g->ip2 : g->ip, 4);
    pm_lock(&g->lk);
    snprintf(g->answered[second], sizeof g->answered[second], "%s", host);
    pm_unlock(&g->lk);
    LOG_LIMIT(64, "LinkSol: %s answered with %u.%u.%u.%u\n", host, ip[0], ip[1], ip[2], ip[3]);
    return 1;
}
int linksol_host_for(const uint8_t ip[4], char* host, size_t size) {
    HleLinkSol* g = &g_hle.linksol;
    int i, found = 0;
    if (!g->on) return 0;
    pm_lock(&g->lk);
    for (i = 1; i >= 0 && !found; i--) /* the NAT address first: it is the server's own unless set */
        if (!memcmp(ip, i ? g->ip2 : g->ip, 4) && g->answered[i][0]) {
            snprintf(host, size, "%s", g->answered[i]);
            found = 1;
        }
    pm_unlock(&g->lk);
    return found;
}
/* A VPN that reads the server name of a TLS hello (Xray's sniffing) connects to that name and drops the address, so
   NPLN's name took the connection to the console's own servers. Without a name it keeps the address. The public
   server serves NPLN without one: its default certificate names the NPLN hosts, and HTTP/2's :authority routes. Other
   servers, and the hosts the public one routes on their name, keep it */
int linksol_unnamed(const char* host) {
    const HleLinkSol* g = &g_hle.linksol;
    return g->on && g->port == 443 && !strcasecmp(g->server, LINKSOL_DEFAULT_SERVER) && strstr(host, ".npln.") != NULL;
}
const unsigned char* linksol_ca(size_t* size) {
    *size = g_hle.linksol.on ? g_hle.linksol.ca_size : 0;
    return *size ? g_hle.linksol.ca : NULL;
}

/* ============================================================ HTTPS */
/* the socket under OpenSSL, blocking within its timeouts */
static int bio_write(BIO* b, const char* data, size_t size, size_t* written) {
    int64_t r = snx_socket_send((SnxSocket*)BIO_get_data(b), data, size, 0, NULL);
    BIO_clear_retry_flags(b);
    if (r <= 0) return 0;
    *written = (size_t)r;
    return 1;
}
static int bio_read(BIO* b, char* data, size_t size, size_t* got) {
    int64_t r = snx_socket_recv((SnxSocket*)BIO_get_data(b), data, size, 0, NULL, NULL);
    BIO_clear_retry_flags(b);
    if (r <= 0) return 0;
    *got = (size_t)r;
    return 1;
}
static long bio_ctrl(BIO* b, int cmd, long num, void* ptr) {
    (void)b, (void)num, (void)ptr;
    return cmd == BIO_CTRL_FLUSH;
}
static int bio_create(BIO* b) {
    BIO_set_init(b, 1);
    return 1;
}
static int add_public_roots(X509_STORE* store) {
    BIO* pem = BIO_new_mem_buf(snx_cacert_pem, (int)snx_cacert_pem_size);
    STACK_OF(X509_INFO)* roots = pem ? PEM_X509_INFO_read_bio(pem, NULL, NULL, NULL) : NULL;
    int ok = roots && sk_X509_INFO_num(roots) > 0;
    for (int i = 0; ok && i < sk_X509_INFO_num(roots); ++i) {
        X509* cert = sk_X509_INFO_value(roots, i)->x509;
        ok = cert && X509_STORE_add_cert(store, cert) == 1;
    }
    sk_X509_INFO_pop_free(roots, X509_INFO_free);
    BIO_free(pem);
    return ok;
}

/* The private and public endpoints have separate trust stores. */
static SSL_CTX* tls_setup(int public_account) {
    HleLinkSol* g = &g_hle.linksol;
    SSL_CTX** slot = public_account ? &g->public_ctx : &g->ctx;
    pm_lock(&g->lk);
    if (!g->bio) {
        BIO_METHOD* m = BIO_meth_new(BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, "linksol socket");
        if (m && BIO_meth_set_write_ex(m, bio_write) && BIO_meth_set_read_ex(m, bio_read) &&
            BIO_meth_set_ctrl(m, bio_ctrl) && BIO_meth_set_create(m, bio_create))
            g->bio = m;
        else
            BIO_meth_free(m);
    }
    if (g->bio && !*slot) {
        SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
        X509_STORE* store = ctx ? SSL_CTX_get_cert_store(ctx) : NULL;
        const unsigned char* p = g->ca;
        X509* ca = public_account ? NULL : d2i_X509(NULL, &p, (long)g->ca_size);
        if (store && (public_account ? add_public_roots(store) : ca && X509_STORE_add_cert(store, ca) == 1) &&
            SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION)) {
            SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
            *slot = ctx;
        } else {
            SSL_CTX_free(ctx);
        }
        X509_free(ca);
        ERR_clear_error();
    }
    SSL_CTX* result = *slot;
    pm_unlock(&g->lk);
    return result;
}

typedef struct Response {
    int status; /* the HTTP status, 0 when there was no answer */
    char* body; /* NUL-terminated, the caller's to free */
    size_t size;
    char why[160]; /* without an answer, why */
} Response;

static int ascii_prefix(const char* s, const char* prefix) { return !strncasecmp(s, prefix, strlen(prefix)); }
/* the head (status line and headers, ending at the blank line) and the body of a whole answer into r */
static void parse_answer(char* data, size_t size, Response* r) {
    char *end = NULL, *line, *body;
    size_t i, head;
    int chunked = 0;
    long long length = -1;
    for (i = 0; i + 3 < size; i++)
        if (!memcmp(data + i, "\r\n\r\n", 4)) {
            end = data + i;
            break;
        }
    if (!end || size < 12 || strncmp(data, "HTTP/1.", 7)) {
        snprintf(r->why, sizeof r->why, "the server's answer isn't HTTP");
        return;
    }
    *end = 0;
    head = (size_t)(end - data) + 4;
    r->status = atoi(data + 9);
    for (line = strstr(data, "\r\n"); line; line = strstr(line, "\r\n")) {
        line += 2;
        if (ascii_prefix(line, "transfer-encoding:") && strstr(line, "chunked")) chunked = 1;
        if (ascii_prefix(line, "content-length:")) length = atoll(line + 15);
    }
    body = data + head;
    size -= head;
    if (chunked) { /* the chunks' data moved together in place */
        size_t in = 0, out = 0;
        for (;;) {
            char* stop;
            unsigned long n = strtoul(body + in, &stop, 16);
            const char* crlf = (const char*)memchr(body + in, '\n', size - in);
            if (!crlf || stop == body + in) break;
            in = (size_t)(crlf - body) + 1;
            if (!n || n > size - in) break;
            memmove(body + out, body + in, n);
            out += n;
            in += n + 2;
            if (in > size) break;
        }
        size = out;
    } else if (length >= 0 && (size_t)length < size) {
        size = (size_t)length;
    }
    r->body = (char*)malloc(size + 1);
    if (!r->body) {
        r->status = 0;
        snprintf(r->why, sizeof r->why, "out of memory");
        return;
    }
    memcpy(r->body, body, size);
    r->body[size] = 0;
    r->size = size;
}
/* limit: stop reading after this many bytes of the answer (0 reads it whole) */
static void request(const char* host, const char* method, const char* path, const char* auth, const char* type,
                    const char* body, Response* r, size_t limit) {
    HleLinkSol* g = &g_hle.linksol;
    SnxSocket* s = NULL;
    SnxSockAddr a;
    SnxTimeval tv = {LINKSOL_TIMEOUT_S, 0};
    SSL* ssl = NULL;
    BIO* bio;
    char* head = NULL;
    char* data = NULL;
    size_t size = 0, cap = 0, done;
    int e;
    int public_account = g->port == 443 && !strcasecmp(g->server, LINKSOL_DEFAULT_SERVER) &&
                         !strcmp(host, LINKSOL_BAAS_HOST);
    SSL_CTX* ctx = tls_setup(public_account);
    if (public_account) host = LINKSOL_DEFAULT_SERVER;
    memset(r, 0, sizeof *r);
    if (!ctx) {
        snprintf(r->why, sizeof r->why, "OpenSSL can't make a TLS context");
        return;
    }
    if ((e = snx_socket_open(&s, SNX_AF_INET, SNX_SOCK_STREAM, SNX_IPPROTO_TCP)) != 0) {
        snprintf(r->why, sizeof r->why, "no socket (error %d)", -e);
        return;
    }
    snx_socket_setsockopt(s, SNX_SOL_SOCKET, SNX_SO_RCVTIMEO, &tv, sizeof tv);
    snx_socket_setsockopt(s, SNX_SOL_SOCKET, SNX_SO_SNDTIMEO, &tv, sizeof tv);
    memset(&a, 0, sizeof a);
    a.family = SNX_AF_INET;
    ((u8*)&a.port)[0] = (u8)(g->port >> 8);
    ((u8*)&a.port)[1] = (u8)g->port;
    memcpy(a.addr, g->ip, 4);
    if ((e = snx_socket_connect(s, &a)) != 0) {
        snprintf(r->why, sizeof r->why, "%s:%u can't be reached (error %d)", g->server, g->port, -e);
        goto done;
    }
    ssl = SSL_new(ctx);
    bio = ssl ? BIO_new(g->bio) : NULL;
    if (!bio) {
        snprintf(r->why, sizeof r->why, "OpenSSL can't make a connection");
        goto done;
    }
    BIO_set_data(bio, s);
    SSL_set_bio(ssl, bio, bio);
    if (!SSL_set_tlsext_host_name(ssl, host) || !SSL_set1_dnsname(ssl, host)) {
        snprintf(r->why, sizeof r->why, "OpenSSL could not configure verification for %s", host);
        goto done;
    }
    if (SSL_connect(ssl) != 1) {
        long v = SSL_get_verify_result(ssl);
        snprintf(r->why, sizeof r->why, "the TLS handshake with %s failed%s%s", host, v != X509_V_OK ? ": " : "",
                 v != X509_V_OK ? X509_verify_cert_error_string(v) : "");
        goto done;
    }
    head = snx_format("%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: inkypaint\r\nAccept: application/json\r\n"
                      "Connection: close\r\n%s%s%s%s%s%sContent-Length: %u\r\n\r\n",
                      method, path, host, auth ? "Authorization: Bearer " : "", auth ? auth : "", auth ? "\r\n" : "",
                      type ? "Content-Type: " : "", type ? type : "", type ? "\r\n" : "",
                      (unsigned)(body ? strlen(body) : 0));
    if (!head || SSL_write_ex(ssl, head, strlen(head), &done) != 1 ||
        (body && *body && SSL_write_ex(ssl, body, strlen(body), &done) != 1)) {
        snprintf(r->why, sizeof r->why, "the request to %s couldn't be sent", host);
        goto done;
    }
    for (;;) { /* the whole answer: the server closes when it is done */
        if (size + 4096 + 1 > cap) {
            char* grown;
            cap = cap ? cap * 2 : 16384;
            if (cap > LINKSOL_RESPONSE_MAX || !(grown = (char*)realloc(data, cap))) {
                snprintf(r->why, sizeof r->why, "the answer from %s is too large", host);
                goto done;
            }
            data = grown;
        }
        u64 wait = plat_ns();
        if (limit && size >= limit) break;
        if (SSL_read_ex(ssl, data + size, cap - size - 1, &done) != 1) {
            /* the read waited for the whole timeout: the answer stopped, it did not end. Some providers freeze the
               connections to foreign servers after the first 16 KB or so, with no reset */
            if (plat_ns() - wait >= (u64)(LINKSOL_TIMEOUT_S - 1) * 1000000000ull) {
                snprintf(r->why, sizeof r->why,
                         "the answer from %s stopped after %zu bytes, and nothing came for %d s: the network froze "
                         "the connection",
                         host, size, LINKSOL_TIMEOUT_S);
                goto done;
            }
            break;
        }
        size += done;
    }
    if (!size) {
        snprintf(r->why, sizeof r->why, "%s closed the connection without an answer", host);
        goto done;
    }
    data[size] = 0;
    parse_answer(data, size, r);
done:
    if (head && body) OPENSSL_cleanse(head, strlen(head));
    free(head);
    free(data);
    SSL_free(ssl); /* and the BIO */
    if (s) snx_socket_unref(s);
    ERR_clear_error();
}

/* ============================================================ network diagnostics */
/* A player behind a filtered network reaches LinkSol through a VPN. Some VPNs read the TLS server name and connect to
   that name, not to the address the game dialled: then the console's own servers answer. These notes and the check
   after the sign-in say in plain words where a connection went */
#define LINKSOL_CHECK_TIMEOUT_S 5
#define LINKSOL_PROBE_NAME      "t-dce9377b-lp1.lp1.t.npln.srv.nintendo.net"
enum { PROBE_LINKSOL, PROBE_OTHER, PROBE_NONE };
typedef struct Probe {
    int err;          /* the stack's error (SNX_E*) of the connect, or of the handshake without a certificate */
    int cls;          /* PROBE_* */
    u64 ms;           /* the connect and the handshake */
    char issuer[128]; /* the common name of the issuer of the server's certificate, "" without one */
} Probe;

static int contains_ci(const char* s, const char* word) {
    size_t n = strlen(word);
    for (; *s; s++)
        if (!strncasecmp(s, word, n)) return 1;
    return 0;
}
static const char* errno_text(int e) {
    switch (e) {
        case SNX_ETIMEDOUT:
        case SNX_EINPROGRESS: return "timeout";
        case SNX_ECONNREFUSED: return "connection refused";
        case SNX_ECONNRESET: return "connection reset";
        case SNX_ECONNABORTED: return "connection closed by the network";
        case SNX_ENETUNREACH: return "network unreachable";
        case SNX_EHOSTUNREACH: return "host unreachable";
        default: return "socket error";
    }
}
/* 1 for 198.18.0.0/15, the addresses that a VPN's fake-IP DNS gives out */
static int fake_ip(const u8 ip[4]) { return ip[0] == 198 && (ip[1] & 0xFE) == 18; }
/* the server's leaf certificate. After a failed check OpenSSL keeps the chain the server sent, not the peer */
static X509* leaf_of(const SSL* ssl) {
    STACK_OF(X509)* chain = SSL_get_peer_cert_chain(ssl);
    if (chain && sk_X509_num(chain) > 0) return sk_X509_value(chain, 0);
    return SSL_get0_peer_certificate(ssl);
}
static void issuer_cn(X509* x, char* out, size_t size) {
    const X509_NAME* name = x ? X509_get_issuer_name(x) : NULL;
    int i = name ? X509_NAME_get_index_by_NID(name, NID_commonName, -1) : -1;
    unsigned char* text = NULL;
    out[0] = 0;
    if (i >= 0 && ASN1_STRING_to_UTF8(&text, X509_NAME_ENTRY_get_data(X509_NAME_get_entry(name, i))) >= 0 && text)
        snprintf(out, size, "%s", (const char*)text);
    OPENSSL_free(text);
}
/* 1 when LinkSol's CA (the SwitchNet Local CA, or a dev server's) issued x */
static int from_linksol_ca(X509* x) {
    const unsigned char* p = g_hle.linksol.ca;
    X509* ca = x ? d2i_X509(NULL, &p, (long)g_hle.linksol.ca_size) : NULL;
    int ours = ca && !X509_NAME_cmp(X509_get_issuer_name(x), X509_get_subject_name(ca));
    X509_free(ca);
    return ours;
}
/* {u8 size, the name} each into "a,b", or "none" */
static void alpn_text(const unsigned char* p, unsigned n, char* out, size_t size) {
    size_t at = 0;
    unsigned i = 0;
    out[0] = 0;
    while (i < n && p[i] && p[i] <= n - i - 1) {
        int w = snprintf(out + at, size - at, "%s%.*s", at ? "," : "", (int)p[i], (const char*)p + i + 1);
        if (w < 0 || (size_t)w >= size - at) break;
        at += (size_t)w;
        i += 1u + p[i];
    }
    if (!out[0]) snprintf(out, size, "none");
}

void linksol_tls_note(struct ssl_st* ssl, struct SnxSocket* s, int ok, int sock_err) {
    SnxSockAddr peer;
    char host[256] = "?", offered[128], issuer[128] = "", result[160];
    const char* sni = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
    const unsigned char* p = NULL;
    unsigned n = 0, port = 0;
    X509* leaf = ok ? NULL : leaf_of(ssl);
    memset(&peer, 0, sizeof peer);
    if (!snx_socket_peer(s, &peer)) {
        port = (unsigned)((const u8*)&peer.port)[0] << 8 | ((const u8*)&peer.port)[1];
        linksol_host_for(peer.addr, host, sizeof host);
    }
    SSL_get0_alpn_protos(ssl, &p, &n);
    alpn_text(p, n, offered, sizeof offered);
    if (ok) {
        SSL_get0_alpn_selected(ssl, &p, &n);
        snprintf(result, sizeof result, "connected (ALPN %.*s)", n ? (int)n : 4, n ? (const char*)p : "none");
    } else {
        long v = SSL_get_verify_result(ssl);
        issuer_cn(leaf, issuer, sizeof issuer);
        snprintf(result, sizeof result, "failed, %s%s%s",
                 sock_err ? errno_text(sock_err)
                 : v != X509_V_OK ? X509_verify_cert_error_string(v)
                                  : "the handshake failed",
                 issuer[0] ? ", certificate issuer " : "", issuer);
    }
    LOG("LinkSol: TLS %s at %u.%u.%u.%u:%u, server name %s, ALPN offered %s: %s\n", host, peer.addr[0], peer.addr[1],
        peer.addr[2], peer.addr[3], port, sni && sni[0] ? sni : "none", offered, result);
    if (ok) return;
    if (leaf && !from_linksol_ca(leaf) && contains_ci(issuer, "nintendo"))
        WARN("LinkSol: the connection to %s reached Nintendo's own server (certificate issuer %s), not LinkSol. A VPN "
             "or proxy sent it to Nintendo by its server name. Turn off the domain sniffing of the VPN, or send the "
             "LinkSol server direct\n",
             host, issuer);
    else if (sock_err)
        WARN("LinkSol: the connection to %s failed (%s). The network did not let the connection to the LinkSol server "
             "through\n",
             host, errno_text(sock_err));
}

/* the console's view of the probe: what answered at the server's address */
static int probe_class(int have_cert, int ours) { return !have_cert ? PROBE_NONE : ours ? PROBE_LINKSOL : PROBE_OTHER; }
static void probe_text(const Probe* p, char* out, size_t size) {
    if (p->cls == PROBE_LINKSOL)
        snprintf(out, size, "reaches LinkSol");
    else if (p->cls == PROBE_OTHER)
        snprintf(out, size, "reaches another server (issuer %s)", p->issuer[0] ? p->issuer : "unknown");
    else
        snprintf(out, size, "no connection (timeout, refused or reset)");
}
/* the advice for the player, from the probe with the server name and the one without */
/* frozen: the download test stopped (download_test), a network that freezes connections to foreign servers */
static const char* check_advice(int named, int unnamed, int vpn, int frozen) {
    if (unnamed == PROBE_LINKSOL && frozen)
        return vpn ? "the network freezes the connections to the LinkSol server after the first kilobytes, so online "
                     "play stops after the first minute. In the VPN, add a rule that sends the LinkSol addresses through "
                     "the VPN (not direct)"
                   : "the network freezes the connections to the LinkSol server after the first kilobytes, so online "
                     "play stops after the first minute. A VPN in TUN mode can help";
    if (named == PROBE_LINKSOL && unnamed == PROBE_LINKSOL) return "LinkSol can be reached. Online play should work";
    /* the game leaves the name out of NPLN's hello (linksol_unnamed, inkypaint_npln.c), so only the name decides */
    if (unnamed == PROBE_LINKSOL && linksol_unnamed(LINKSOL_PROBE_NAME))
        return named == PROBE_OTHER
                   ? "a VPN or proxy sends connections that name Nintendo's servers to Nintendo. inkypaint leaves the "
                     "name out of them, so online play should work"
                   : "this network blocks connections that name Nintendo's servers. inkypaint leaves the name out of "
                     "them, so online play should work";
    if (unnamed == PROBE_LINKSOL)
        return named == PROBE_OTHER
                   ? "a VPN or proxy sends connections that name Nintendo's servers to Nintendo. Turn off the domain "
                     "sniffing of the VPN, or add a rule that sends the LinkSol server direct"
                   : "this network blocks connections that name Nintendo's servers. inkypaint leaves the name out "
                     "where it can, but some features can fail. A VPN in TUN mode can help";
    if (unnamed == PROBE_OTHER)
        return "the address of the LinkSol server goes to another server. Check the DNS and the rules of the VPN";
    return vpn ? "the LinkSol server can't be reached. Run the VPN in TUN mode, or add a rule that sends the LinkSol "
                 "server direct"
               : "the LinkSol server can't be reached from this network. A firewall or the provider blocks it. A VPN "
                 "in TUN mode can help";
}

/* a TLS handshake with the server's address on port 443, which reads the certificate and sends no data */
static void probe(SSL_CTX* ctx, const char* name, Probe* out) {
    HleLinkSol* g = &g_hle.linksol;
    SnxSocket* s = NULL;
    SnxSockAddr a;
    SnxTimeval tv = {LINKSOL_CHECK_TIMEOUT_S, 0};
    SSL* ssl = NULL;
    BIO* bio;
    X509* leaf;
    u64 start = plat_ns();
    memset(out, 0, sizeof *out);
    out->cls = PROBE_NONE;
    if ((out->err = -snx_socket_open(&s, SNX_AF_INET, SNX_SOCK_STREAM, SNX_IPPROTO_TCP)) != 0) return;
    snx_socket_setsockopt(s, SNX_SOL_SOCKET, SNX_SO_RCVTIMEO, &tv, sizeof tv);
    snx_socket_setsockopt(s, SNX_SOL_SOCKET, SNX_SO_SNDTIMEO, &tv, sizeof tv);
    memset(&a, 0, sizeof a);
    a.family = SNX_AF_INET;
    ((u8*)&a.port)[0] = 443 >> 8;
    ((u8*)&a.port)[1] = 443 & 0xFF;
    memcpy(a.addr, g->ip, 4);
    out->err = -snx_socket_connect(s, &a);
    if (!out->err && (ssl = SSL_new(ctx)) != NULL && (bio = BIO_new(g->bio)) != NULL) {
        BIO_set_data(bio, s);
        SSL_set_bio(ssl, bio, bio);
        if (name) SSL_set_tlsext_host_name(ssl, name);
        SSL_connect(ssl);
        leaf = leaf_of(ssl);
        issuer_cn(leaf, out->issuer, sizeof out->issuer);
        out->cls = probe_class(leaf != NULL, from_linksol_ca(leaf));
        if (!leaf) out->err = SNX_ECONNRESET;
    }
    out->ms = (plat_ns() - start) / 1000000;
    SSL_free(ssl); /* and the BIO */
    snx_socket_unref(s);
    ERR_clear_error();
}

/* the interfaces that look like a VPN's (up, IPv4, not the loopback): point-to-point, or a VPN's word in the name */
static int vpn_name(const char* name) {
    static const char* const words[] = {"tun",  "utun",    "wintun",  "wg",      "tap",     "sing",   "xray",
                                        "v2ray", "clash", "hiddify", "nekoray", "outline", "amnezia"};
    size_t i;
    for (i = 0; i < sizeof words / sizeof words[0]; i++)
        if (contains_ci(name, words[i])) return 1;
    return 0;
}
static void list_add(char* list, size_t size, const char* name) {
    size_t n = strlen(list), k = strlen(name);
    const char* at = list;
    while (*at) { /* listed already: "a, b" */
        const char* end = strstr(at, ", ");
        size_t len = end ? (size_t)(end - at) : strlen(at);
        if (len == k && !strncmp(at, name, k)) return;
        at += len + (end ? 2 : 0);
    }
    snprintf(list + n, size - n, "%s%s", n ? ", " : "", name);
}
#ifdef _WIN32
static int vpn_interfaces(char* list, size_t size) {
    ULONG bytes = 16384;
    IP_ADAPTER_ADDRESSES *all = NULL, *a;
    ULONG r = ERROR_BUFFER_OVERFLOW;
    int count = 0;
    list[0] = 0;
    while (r == ERROR_BUFFER_OVERFLOW) {
        free(all);
        if (!(all = (IP_ADAPTER_ADDRESSES*)malloc(bytes))) return 0;
        r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                 NULL, all, &bytes);
    }
    for (a = r == NO_ERROR ? all : NULL; a; a = a->Next) {
        char name[128] = "", description[128] = "";
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || !a->FirstUnicastAddress)
            continue;
        WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, name, sizeof name, NULL, NULL);
        WideCharToMultiByte(CP_UTF8, 0, a->Description, -1, description, sizeof description, NULL, NULL);
        if (a->IfType == IF_TYPE_PPP || a->IfType == IF_TYPE_TUNNEL || vpn_name(name) || vpn_name(description)) {
            char both[260];
            snprintf(both, sizeof both, "%s (%s)", name, description);
            list_add(list, size, both);
            count++;
        }
    }
    free(all);
    return count;
}
#else
static int vpn_interfaces(char* list, size_t size) {
    struct ifaddrs *all = NULL, *a;
    int count = 0;
    list[0] = 0;
    if (getifaddrs(&all)) return 0;
    for (a = all; a; a = a->ifa_next) {
        size_t before = strlen(list);
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !(a->ifa_flags & IFF_UP) ||
            (a->ifa_flags & IFF_LOOPBACK) || !((a->ifa_flags & IFF_POINTOPOINT) || vpn_name(a->ifa_name)))
            continue;
        list_add(list, size, a->ifa_name);
        count += strlen(list) != before;
    }
    freeifaddrs(all);
    return count;
}
#endif
/* The programs that change where the game's connections go, by their process names (lower case, without .exe).
   A DPI bypass (zapret's winws and nfqws) sends decoy packets before the TLS hello: LinkSol got them in place of NPLN's
   hello, and the game went back to the Plaza 19 s after it connected. A VPN client is listed so that the log says
   which one to change */
typedef struct {
    const char *process, *name;
    int dpi;
} NetTool;
static const NetTool net_tools[] = {
    {"winws", "zapret (winws)", 1},     {"nfqws", "zapret (nfqws)", 1},     {"tpws", "zapret (tpws)", 1},
    {"goodbyedpi", "GoodbyeDPI", 1},    {"ciadpi", "ByeDPI", 1},            {"byedpi", "ByeDPI", 1},
    {"spoofdpi", "SpoofDPI", 1},        {"v2rayn", "v2rayN", 0},            {"xray", "Xray", 0},
    {"sing-box", "sing-box", 0},        {"nekoray", "NekoRay", 0},          {"nekobox", "NekoBox", 0},
    {"throne", "Throne", 0},            {"hiddify", "Hiddify", 0},          {"happ", "Happ", 0},
    {"clash-verge", "Clash Verge", 0},  {"verge-mihomo", "mihomo", 0},      {"mihomo", "mihomo", 0},
    {"v2raya", "v2rayA", 0},            {"amneziavpn", "AmneziaVPN", 0},    {"amneziawg", "AmneziaWG", 0},
    {"outline", "Outline", 0},          {"outline-client", "Outline", 0},
};
/* a process name: the tool it is, or NULL */
static const NetTool* net_tool(const char* process) {
    char name[64];
    size_t i, n = strlen(process);
    if (n >= sizeof name) return NULL;
    for (i = 0; i <= n; i++) name[i] = (char)tolower((unsigned char)process[i]);
    if (n > 4 && !strcmp(name + n - 4, ".exe")) name[n - 4] = 0;
    for (i = 0; i < sizeof net_tools / sizeof net_tools[0]; i++)
        if (!strcmp(name, net_tools[i].process)) return &net_tools[i];
    return NULL;
}
static void tool_add(const char* process, char* list, size_t size, int* dpi) {
    const NetTool* t = net_tool(process);
    if (!t) return;
    list_add(list, size, t->name);
    *dpi |= t->dpi;
}
/* the tools that run now, in list ("a, b"): 0 none, 1 some, 2 a DPI bypass among them */
static int net_tools_running(char* list, size_t size) {
    int dpi = 0;
    list[0] = 0;
#if defined(_WIN32)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W e;
        if (snap == INVALID_HANDLE_VALUE) return 0;
        e.dwSize = sizeof e;
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
            char name[MAX_PATH];
            if (WideCharToMultiByte(CP_UTF8, 0, e.szExeFile, -1, name, sizeof name, NULL, NULL))
                tool_add(name, list, size, &dpi);
        }
        CloseHandle(snap);
    }
#elif defined(__APPLE__)
    {
        int n = proc_listallpids(NULL, 0), i;
        pid_t* pids = n > 0 ? (pid_t*)calloc((size_t)n + 64, sizeof *pids) : NULL;
        if (!pids) return 0;
        n = proc_listallpids(pids, (int)(((size_t)n + 64) * sizeof *pids));
        for (i = 0; i < n; i++) {
            char name[256];
            if (proc_name(pids[i], name, sizeof name) > 0) tool_add(name, list, size, &dpi);
        }
        free(pids);
    }
#else
    {
        DIR* d = opendir("/proc");
        struct dirent* e;
        if (!d) return 0;
        while ((e = readdir(d)) != NULL) {
            char path[64], name[64];
            FILE* f;
            if (!isdigit((unsigned char)e->d_name[0])) continue;
            snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
            if (!(f = fopen(path, "r"))) continue;
            if (fgets(name, sizeof name, f)) {
                name[strcspn(name, "\n")] = 0;
                tool_add(name, list, size, &dpi);
            }
            fclose(f);
        }
        closedir(d);
    }
#endif
    return list[0] ? 1 + dpi : 0;
}
/* a proxy's URL without its user and password */
static void proxy_log(const char* what, const char* url) {
    const char* scheme = strstr(url, "://");
    const char* host = scheme ? scheme + 3 : url;
    const char* at = strchr(host, '@');
    const char* slash = strchr(host, '/');
    if (at && (!slash || at < slash)) host = at + 1;
    LOG("LinkSol: network check: proxy %s=%.*s%s\n", what, scheme ? (int)(scheme + 3 - url) : 0, url, host);
}
static int proxies(void) {
    static const char* const names[] = {"HTTPS_PROXY", "https_proxy", "HTTP_PROXY",
                                        "http_proxy",  "ALL_PROXY",   "all_proxy"};
    size_t i;
    int found = 0;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        const char* v = getenv(names[i]);
        if (v && v[0]) {
            proxy_log(names[i], v);
            found = 1;
        }
    }
#ifdef _WIN32
    {
        const char* key = "Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
        DWORD enable = 0, size = sizeof enable;
        char server[512];
        if (RegGetValueA(HKEY_CURRENT_USER, key, "ProxyEnable", RRF_RT_REG_DWORD, NULL, &enable, &size) ==
                ERROR_SUCCESS &&
            enable) {
            size = sizeof server;
            if (RegGetValueA(HKEY_CURRENT_USER, key, "ProxyServer", RRF_RT_REG_SZ, NULL, server, &size) !=
                ERROR_SUCCESS)
                server[0] = 0;
            proxy_log("Windows ProxyServer", server[0] ? server : "(none)");
            found = 1;
        }
    }
#endif
    return found;
}

static int download_test(void);
/* once, after the sign-in, on the worker: where the server's address goes, and why it may not be reached */
static void network_check(void) {
    HleLinkSol* g = &g_hle.linksol;
    const u8* ip = g->ip;
    char vpn[512], tool_list[256], named_text[192], unnamed_text[192];
    int vpns, proxy, tools, frozen, fake = fake_ip(ip);
    const char* advice;
    Probe named, unnamed;
    SSL_CTX* ctx;
    LOG("LinkSol: network check: server %s at %u.%u.%u.%u%s\n", g->server, ip[0], ip[1], ip[2], ip[3],
        fake ? ", an address in 198.18.0.0/15: a VPN gives fake addresses (fake-IP DNS)" : "");
    vpns = vpn_interfaces(vpn, sizeof vpn);
    if (vpns)
        LOG("LinkSol: network check: interfaces that look like a VPN: %s\n", vpn);
    else
        LOG("LinkSol: network check: no interface looks like a VPN\n");
    tools = net_tools_running(tool_list, sizeof tool_list);
    if (tools)
        LOG("LinkSol: network check: programs that change the network: %s\n", tool_list);
    if (tools == 2)
        WARN("LinkSol: network check: a DPI bypass runs (%s). Its decoy packets can reach the LinkSol server in place of "
             "the game's own, and the game then goes back to the Plaza. Add %u.%u.%u.%u and %s to its exclude list, "
             "or stop it while you play\n",
             tool_list, ip[0], ip[1], ip[2], ip[3], g->server);
    proxy = proxies();
    if (proxy)
        LOG("LinkSol: network check: the game does not use a system proxy, so a VPN must run in TUN mode for online "
            "play\n");
    tls_setup(0); /* the BIO method */
    ctx = g->bio ? SSL_CTX_new(TLS_client_method()) : NULL;
    if (!ctx || !SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION)) {
        SSL_CTX_free(ctx);
        LOG("LinkSol: network check: OpenSSL can't make a TLS context: no probes\n");
        return;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL); /* the certificate is read, not trusted: nothing is sent */
    probe(ctx, LINKSOL_PROBE_NAME, &named);
    probe(ctx, NULL, &unnamed);
    SSL_CTX_free(ctx);
    probe_text(&named, named_text, sizeof named_text);
    probe_text(&unnamed, unnamed_text, sizeof unnamed_text);
    LOG("LinkSol: network check: probe with the server name %s: %s after %llu ms, issuer %s: %s\n", LINKSOL_PROBE_NAME,
        named.err ? errno_text(named.err) : "connected", (unsigned long long)named.ms,
        named.issuer[0] ? named.issuer : "none", named_text);
    LOG("LinkSol: network check: probe without a server name: %s after %llu ms, issuer %s: %s\n",
        unnamed.err ? errno_text(unnamed.err) : "connected", (unsigned long long)unnamed.ms,
        unnamed.issuer[0] ? unnamed.issuer : "none", unnamed_text);
    frozen = unnamed.cls == PROBE_LINKSOL && download_test() < 0;
    advice = check_advice(named.cls, unnamed.cls, vpns || fake || proxy, frozen);
    if (!frozen && unnamed.cls == PROBE_LINKSOL && (named.cls == PROBE_LINKSOL || linksol_unnamed(LINKSOL_PROBE_NAME)))
        LOG("LinkSol: network check: summary: %s\n", advice);
    else
        WARN("LinkSol: network check: summary: %s\n", advice);
}

/* ============================================================ the sign-in */
/* base64 or base64url text into out (size bytes, with a NUL): the bytes' count, or -1 */
static long base64_decode(const char* in, size_t n, unsigned char* out, size_t size) {
    unsigned buffer = 0;
    int bits = 0;
    size_t o = 0, i;
    for (i = 0; i < n; i++) {
        int c = (unsigned char)in[i], v;
        if (c >= 'A' && c <= 'Z')
            v = c - 'A';
        else if (c >= 'a' && c <= 'z')
            v = c - 'a' + 26;
        else if (c >= '0' && c <= '9')
            v = c - '0' + 52;
        else if (c == '+' || c == '-')
            v = 62;
        else if (c == '/' || c == '_')
            v = 63;
        else if (c == '=')
            break;
        else
            continue;
        buffer = (buffer << 6 | (unsigned)v) & 0xFFFFFF;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o + 1 >= size) return -1;
            out[o++] = (unsigned char)(buffer >> bits);
        }
    }
    out[o] = 0;
    return (long)o;
}
/* a JWT's claims, read without its signature checked: the token came over a verified connection to be handed back
   to the server that signed it, and only when to renew it and whom it names are read */
static cJSON* jwt_claims(const char* jwt) {
    const char *a = strchr(jwt, '.'), *b = a ? strchr(a + 1, '.') : NULL;
    unsigned char text[LINKSOL_TOKEN_MAX];
    if (!b || base64_decode(a + 1, (size_t)(b - a - 1), text, sizeof text) < 0) return NULL;
    return cJSON_Parse((const char*)text);
}
static void form_escape(char* out, size_t size, const char* in) {
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *in && o + 4 < size; in++) {
        unsigned char c = (unsigned char)*in;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = 0;
}
static const char* json_text(const cJSON* o, const char* key) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : NULL;
}
/* POST /login with the user name and password: the tokens into g_hle.linksol, under sign_lk: 0, or -1 with
   g_hle.linksol.failure saying why */
static int sign_in_now(void) {
    HleLinkSol* g = &g_hle.linksol;
    char user[3 * sizeof g->user], password[3 * sizeof g->password], *form;
    const char *id, *access, *error;
    cJSON *json, *claims;
    Response r;
    i64 expiry = (i64)time(NULL) + 1800;
    u64 account = 0;
    form_escape(user, sizeof user, g->user);
    form_escape(password, sizeof password, g->password);
    form = snx_format("username=%s&password=%s", user, password);
    OPENSSL_cleanse(password, sizeof password);
    request(LINKSOL_BAAS_HOST, "POST", "/login", NULL, "application/x-www-form-urlencoded", form, &r, 0);
    if (form) OPENSSL_cleanse(form, strlen(form));
    free(form);
    json = r.body ? cJSON_Parse(r.body) : NULL;
    id = json_text(json, "idToken");
    access = json_text(json, "accessToken");
    error = json_text(json, "error");
    pm_lock(&g->lk);
    if (!r.status)
        snprintf(g->failure, sizeof g->failure, "%s", r.why);
    else if (r.status != 200)
        snprintf(g->failure, sizeof g->failure, "the server refused the sign-in (HTTP %d): %.160s", r.status,
                 error    ? error
                 : r.body ? r.body
                          : "");
    else if (!id || !*id || strlen(id) >= sizeof g->id_token)
        snprintf(g->failure, sizeof g->failure, "the server's answer to the sign-in has no id token");
    pm_unlock(&g->lk);
    if (r.status == 200 && id && *id && strlen(id) < sizeof g->id_token) {
        claims = jwt_claims(id);
        if (claims) {
            const cJSON* exp = cJSON_GetObjectItemCaseSensitive(claims, "exp");
            const char* sub = json_text(claims, "sub");
            if (cJSON_IsNumber(exp)) expiry = (i64)exp->valuedouble;
            if (sub && strlen(sub) <= 16 && strspn(sub, "0123456789abcdefABCDEF") == strlen(sub))
                account = strtoull(sub, NULL, 16);
            cJSON_Delete(claims);
        }
        pm_lock(&g->lk);
        strcpy(g->id_token, id);
        snprintf(g->access_token, sizeof g->access_token, "%s", access ? access : "");
        g->expiry = expiry;
        g->account_id = account;
        g->failed_ns = 0;
        pm_unlock(&g->lk);
        cJSON_Delete(json);
        free(r.body);
        WARN("LinkSol: signed in as %s%s\n", g->user, g_settings.link_sol_dev_server ? " on the dev server" : "");
        return 0;
    }
    pm_lock(&g->lk);
    g->failed_ns = plat_ns();
    g->id_token[0] = g->access_token[0] = 0;
    pm_unlock(&g->lk);
    WARN("LinkSol: the sign-in failed: %s. The game gets no id token, and fails to go online (2321-4992)\n", g->failure);
    cJSON_Delete(json);
    free(r.body);
    return -1;
}
int linksol_sign_in(void) {
    HleLinkSol* g = &g_hle.linksol;
    int rc = -1, fresh, cooling;
    if (!g->on) return -1;
    pm_lock(&g->sign_lk);
    pm_lock(&g->lk);
    fresh = g->id_token[0] && (i64)time(NULL) + LINKSOL_EXPIRY_MARGIN_S < g->expiry;
    cooling = g->failed_ns && plat_ns() - g->failed_ns < LINKSOL_RETRY_NS;
    pm_unlock(&g->lk);
    if (fresh)
        rc = 0;
    else if (cooling) /* a refused password, again on every call, would only be refused again: the server limits them */
        LOG_LIMIT(8, "LinkSol: no sign-in again yet, the last failed: %s\n", g->failure);
    else
        rc = sign_in_now();
    pm_unlock(&g->sign_lk);
    return rc;
}
size_t linksol_id_token(char* out, size_t size) {
    size_t n;
    pm_lock(&g_hle.linksol.lk);
    n = strlen(g_hle.linksol.id_token);
    if (n >= size) n = 0;
    memcpy(out, g_hle.linksol.id_token, n);
    out[n] = 0;
    pm_unlock(&g_hle.linksol.lk);
    return n;
}
u64 linksol_account_id(void) {
    u64 id;
    pm_lock(&g_hle.linksol.lk);
    id = g_hle.linksol.account_id;
    pm_unlock(&g_hle.linksol.lk);
    return id;
}

/* ============================================================ the emulator API */
/* a request to the emulator API (/emulator/v1/...) with the access token, signing in first when needed */
static void api_part(const char* method, const char* path, const char* json, Response* r, size_t limit) {
    char token[LINKSOL_TOKEN_MAX];
    memset(r, 0, sizeof *r);
    if (linksol_sign_in()) {
        snprintf(r->why, sizeof r->why, "not signed in");
        return;
    }
    pm_lock(&g_hle.linksol.lk);
    strcpy(token, g_hle.linksol.access_token);
    pm_unlock(&g_hle.linksol.lk);
    if (!token[0]) {
        snprintf(r->why, sizeof r->why, "the sign-in gave no access token");
        return;
    }
    request(LINKSOL_BAAS_HOST, method, path, token, json ? "application/json" : NULL, json, r, limit);
    if (r->status && (r->status < 200 || r->status >= 300))
        LOG_LIMIT(16, "LinkSol: %s %s: HTTP %d\n", method, path, r->status);
}
static void api(const char* method, const char* path, const char* json, Response* r) { api_part(method, path, json, r, 0); }

/* ============================================================ BCAT delivery cache */
/* Manifest paths and SHA-256 validation adapted from LinkSol-Citrosis's bcat/backend/linksol_backend.cpp,
   Copyright 2026 citron Emulator Project, GPL-2.0-or-later. Only safe directory/file components enter paths. */
static int bcat_name(const char* name) {
    size_t n = strlen(name);
    if (!n || n > 31 || !strcmp(name, ".") || !strcmp(name, "..")) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.')) return 0;
    }
    return 1;
}
char* linksol_bcat_path(const char* directory, const char* file) {
    if (!bcat_name(directory) || (file && !bcat_name(file))) return NULL;
    return file ? snx_format("%sbcat/%s/%s", g_datadir, directory, file) :
                  snx_format("%sbcat/%s", g_datadir, directory);
}
static int bcat_hash(const void* data, size_t size, const char* expected) {
    unsigned char digest[32];
    unsigned int length;
    static const char hex[] = "0123456789abcdef";
    if (!EVP_Digest(data, size, digest, &length, EVP_sha256(), NULL) || length != 32) return 0;
    for (unsigned i = 0; i < 32; i++)
        if (expected[2 * i] != hex[digest[i] >> 4] || expected[2 * i + 1] != hex[digest[i] & 15]) return 0;
    return 1;
}
static int bcat_manifest(const cJSON* directories) {
    const cJSON *dir, *file;
    if (!cJSON_IsArray(directories) || cJSON_GetArraySize(directories) > 64) return 0;
    cJSON_ArrayForEach(dir, directories) {
        const cJSON* files = cJSON_GetObjectItemCaseSensitive(dir, "files");
        if (!bcat_name(json_text(dir, "name")) || !cJSON_IsArray(files) || cJSON_GetArraySize(files) > 4096) return 0;
        cJSON_ArrayForEach(file, files) {
            const char* hash = json_text(file, "sha256");
            if (!bcat_name(json_text(file, "name")) || strlen(hash) != 64) return 0;
            for (unsigned i = 0; i < 64; i++)
                if (!((hash[i] >= '0' && hash[i] <= '9') || (hash[i] >= 'a' && hash[i] <= 'f'))) return 0;
        }
    }
    return 1;
}
int linksol_bcat_sync(const char* only_directory) {
    Response manifest;
    cJSON *json, *directories, *dir, *file;
    char path[256];
    unsigned downloaded = 0, cached = 0, failed = 0;
    if (!linksol_on()) return 0; /* offline retains the local cache */
    if (only_directory && !bcat_name(only_directory)) return -1;
    pm_lock(&g_hle.linksol.bcat_lk);
    snprintf(path, sizeof path, "/emulator/v1/bcat/%016llx", (unsigned long long)g_hle.kernel.title_id);
    api("GET", path, NULL, &manifest);
    json = manifest.status == 200 && manifest.body ? cJSON_Parse(manifest.body) : NULL;
    directories = cJSON_GetObjectItemCaseSensitive(json, "directories");
    if (!bcat_manifest(directories)) {
        WARN("LinkSol: BCAT manifest unavailable or invalid (HTTP %d%s%s); keeping cached files\n", manifest.status,
             manifest.why[0] ? ", " : "", manifest.why);
        free(manifest.body);
        cJSON_Delete(json);
        pm_unlock(&g_hle.linksol.bcat_lk);
        return -1;
    }
    cJSON_ArrayForEach(dir, directories) {
        const char* dn = json_text(dir, "name");
        char* folder;
        if (only_directory && strcmp(only_directory, dn)) continue;
        folder = linksol_bcat_path(dn, NULL);
        if (!folder || snx_mkdirs(folder)) {
            free(folder);
            failed++;
            continue;
        }
        free(folder);
        cJSON_ArrayForEach(file, cJSON_GetObjectItemCaseSensitive(dir, "files")) {
            const char *fn = json_text(file, "name"), *hash = json_text(file, "sha256");
            char* local = linksol_bcat_path(dn, fn);
            char* temporary = snx_format("%s.part", local);
            size_t size = 0;
            void* bytes = snx_read_file(local, &size);
            if (bytes && bcat_hash(bytes, size, hash)) {
                cached++;
            } else {
                Response response;
                snprintf(path, sizeof path, "/emulator/v1/bcat/%016llx/%s/%s",
                         (unsigned long long)g_hle.kernel.title_id, dn, fn);
                api("GET", path, NULL, &response);
                if (response.status == 200 && bcat_hash(response.body, response.size, hash) &&
                    !snx_write_file(temporary, response.body, response.size) && !plat_replace_file(temporary, local))
                    downloaded++;
                else {
                    failed++;
                    WARN("LinkSol: BCAT %s/%s failed (HTTP %d%s%s); cached file retained\n", dn, fn, response.status,
                         response.why[0] ? ", " : "", response.why);
                }
                free(response.body);
            }
            free(bytes);
            free(temporary);
            free(local);
        }
    }
    LOG("LinkSol: BCAT sync: %u downloaded, %u cached, %u failed\n", downloaded, cached, failed);
    free(manifest.body);
    cJSON_Delete(json);
    pm_unlock(&g_hle.linksol.bcat_lk);
    return failed ? -1 : 0;
}

/* The network check's download test: the first LINKSOL_TEST_BYTES of the largest BCAT file. A handshake stays under
   16 KB, and some providers freeze a connection to a foreign server only after that, with no reset. NPLN's stream
   then stops, and the game goes back to the Plaza */
#define LINKSOL_TEST_BYTES (64u * 1024u)
static int download_test(void) {
    Response manifest, part;
    char path[256];
    cJSON *json, *dir, *file;
    unsigned tries = 0;
    int result = 0; /* 1 passed, -1 failed */
    u64 start = 0;
    memset(&part, 0, sizeof part);
    snprintf(path, sizeof path, "/emulator/v1/bcat/%016llx", (unsigned long long)g_hle.kernel.title_id);
    api("GET", path, NULL, &manifest);
    json = manifest.status == 200 && manifest.body ? cJSON_Parse(manifest.body) : NULL;
    /* the first file of LINKSOL_TEST_BYTES: a manifest without sizes is tried in order, a few files */
    cJSON_ArrayForEach(dir, cJSON_GetObjectItemCaseSensitive(json, "directories")) {
        cJSON_ArrayForEach(file, cJSON_GetObjectItemCaseSensitive(dir, "files")) {
            const cJSON* n = cJSON_GetObjectItemCaseSensitive(file, "size");
            const char *dn = json_text(dir, "name"), *fn = json_text(file, "name");
            if (result || tries >= 8 || !bcat_name(dn) || !bcat_name(fn) ||
                (cJSON_IsNumber(n) && n->valuedouble < LINKSOL_TEST_BYTES))
                continue;
            tries++;
            snprintf(path, sizeof path, "/emulator/v1/bcat/%016llx/%s/%s", (unsigned long long)g_hle.kernel.title_id,
                     dn, fn);
            free(part.body);
            start = plat_ns();
            api_part("GET", path, NULL, &part, LINKSOL_TEST_BYTES);
            if (part.status == 200 && part.size >= LINKSOL_TEST_BYTES / 2)
                result = 1;
            else if (part.status != 200)
                result = -1;
        }
    }
    if (result > 0)
        LOG("LinkSol: network check: download test: %u KB in %llu ms, no freeze\n", LINKSOL_TEST_BYTES / 1024,
            (unsigned long long)((plat_ns() - start) / 1000000));
    else if (result < 0)
        WARN("LinkSol: network check: download test failed: %s. The LinkSol addresses are %u.%u.%u.%u and "
             "%u.%u.%u.%u\n",
             part.why[0] ? part.why : "no answer", g_hle.linksol.ip[0], g_hle.linksol.ip[1], g_hle.linksol.ip[2],
             g_hle.linksol.ip[3], g_hle.linksol.ip2[0], g_hle.linksol.ip2[1], g_hle.linksol.ip2[2], g_hle.linksol.ip2[3]);
    else
        LOG("LinkSol: network check: no download test (no file of %u KB on the server%s%s)\n", LINKSOL_TEST_BYTES / 1024,
            manifest.why[0] ? ": " : "", manifest.why);
    free(part.body);
    cJSON_Delete(json);
    free(manifest.body);
    return result;
}

/* a friend of the API's list ({id, nickname, login, state, appId, appField, imageUrl, isFavorite}) into f: 0, or -1 */
static int parse_friend(const cJSON* j, LinkSolFriend* f) {
    const char *id = json_text(j, "id"), *nick = json_text(j, "nickname"), *login = json_text(j, "login");
    const char *state = json_text(j, "state"), *app = json_text(j, "appId"), *field = json_text(j, "appField");
    const char* image = json_text(j, "imageUrl");
    unsigned char bytes[LINKSOL_FIELD_MAX + 4];
    long n;
    memset(f, 0, sizeof *f);
    if (!id || !(f->nsa_id = strtoull(id, NULL, 16))) return -1;
    snprintf(f->nickname, sizeof f->nickname, "%s", nick && *nick ? nick : login ? login : "");
    f->status = state && !strcmp(state, "PLAYING") ? 2 : state && !strcmp(state, "ONLINE") ? 1 : 0;
    f->title_id = app && *app ? strtoull(app, NULL, 16) : 0;
    f->favorite = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "isFavorite"));
    if (field && (n = base64_decode(field, strlen(field), bytes, sizeof bytes)) > 0) {
        f->field_size = (u32)(n < LINKSOL_FIELD_MAX ? n : LINKSOL_FIELD_MAX);
        memcpy(f->field, bytes, f->field_size);
    }
    snprintf(f->image_url, sizeof f->image_url, "%s", image ? image : "");
    return 0;
}
/* GET /emulator/v1/friends into the cache, on the worker */
static void fetch_friends(void) {
    HleLinkSol* g = &g_hle.linksol;
    LinkSolFriend* list = (LinkSolFriend*)malloc(LINKSOL_FRIENDS_MAX * sizeof *list);
    Response r;
    cJSON *json, *friends, *e;
    u32 n = 0;
    int ok = 0;
    api("GET", "/emulator/v1/friends", NULL, &r);
    json = r.status == 200 && r.body ? cJSON_Parse(r.body) : NULL;
    friends = cJSON_GetObjectItemCaseSensitive(json, "friends");
    if (cJSON_IsArray(friends) && list) {
        cJSON_ArrayForEach(e, friends) if (n < LINKSOL_FRIENDS_MAX && !parse_friend(e, &list[n])) n++;
        ok = 1;
    } else if (!r.status) {
        LOG_LIMIT(8, "LinkSol: the friend list: %s\n", r.why);
    }
    cJSON_Delete(json);
    free(r.body);
    pm_lock(&g->lk);
    if (ok) {
        if (!g->have_friends || n != g->friend_count) LOG("LinkSol: %u friends\n", n);
        memcpy(g->friends, list, n * sizeof *list);
        g->friend_count = n;
        g->have_friends = 1;
    }
    g->fetched_ns = plat_ns();
    g->fetches++;
    pc_broadcast(&g->cv);
    pm_unlock(&g->lk);
    free(list);
}
/* a picture's https URL on a console server's host, which the server answers for, fetched into the image's slot */
static void fetch_image(u64 nsa_id, const char* url) {
    HleLinkSol* g = &g_hle.linksol;
    char host[256];
    const char *rest, *slash;
    Response r;
    int i;
    memset(&r, 0, sizeof r);
    if (!strncmp(url, "https://", 8)) {
        rest = url + 8;
        slash = strchr(rest, '/');
        snprintf(host, sizeof host, "%.*s", slash ? (int)(slash - rest) : (int)strlen(rest), rest);
        if (is_console_host(host)) request(host, "GET", slash ? slash : "/", NULL, NULL, NULL, &r, 0);
    }
    pm_lock(&g->lk);
    for (i = 0; i < LINKSOL_IMAGES_MAX; i++)
        if (g->images[i].state == 1 && g->images[i].nsa_id == nsa_id) {
            if (r.status == 200 && r.size && r.size <= LINKSOL_IMAGE_MAX) {
                g->images[i].jpeg = (unsigned char*)r.body;
                g->images[i].size = (u32)r.size;
                g->images[i].state = 2;
                r.body = NULL;
            } else {
                g->images[i].state = 3;
            }
        }
    pc_broadcast(&g->cv);
    pm_unlock(&g->lk);
    free(r.body);
}

/* ============================================================ the worker */
static void worker(void* arg) {
    HleLinkSol* g = &g_hle.linksol;
    int checked = 0; /* network_check has run */
    (void)arg;
    linksol_sign_in(); /* the first: the game's own then finds a token */
    pm_lock(&g->lk);
    if (!g->presence[0] && g_hle.kernel.title_id) { /* the game's own presence comes later, or never: say it plays */
        snprintf(g->presence, sizeof g->presence, "{\"state\":\"PLAYING\",\"appId\":\"%016llx\",\"appField\":\"\"}",
                 (unsigned long long)g_hle.kernel.title_id);
    }
    for (;;) {
        u64 now = plat_ns(), image = 0;
        int friends = g->want_friends && (!g->fetched_ns || now - g->fetched_ns > LINKSOL_REFRESH_NS);
        int presence = g->presence[0] && (!g->presence_ns || now - g->presence_ns > LINKSOL_PRESENCE_MIN_NS) &&
                       (strcmp(g->presence, g->presence_sent) || now - g->presence_ns > LINKSOL_PRESENCE_KEEP_NS);
        char url[256], body[sizeof g->presence];
        int i;
        url[0] = 0;
        for (i = 0; i < LINKSOL_IMAGES_MAX && !image; i++)
            if (g->images[i].state == 1) image = g->images[i].nsa_id;
        for (i = 0; image && i < (int)g->friend_count; i++) /* the friend's picture's URL, from the list */
            if (g->friends[i].nsa_id == image) snprintf(url, sizeof url, "%s", g->friends[i].image_url);
        if (!friends && !presence && !image && !checked) { /* idle for the first time: the sign-in is done */
            checked = 1;
            pm_unlock(&g->lk);
            network_check();
            pm_lock(&g->lk);
            continue;
        }
        if (!friends && !presence && !image) {
            pc_wait(&g->cv, &g->lk, 5000000000ll);
            continue;
        }
        if (presence) strcpy(body, g->presence);
        pm_unlock(&g->lk);
        if (friends) fetch_friends();
        if (image) fetch_image(image, url);
        if (presence) {
            Response r;
            api("POST", "/emulator/v1/presence", body, &r);
            LOG("LinkSol: presence %.60s answered %d\n", body, r.status);
            free(r.body);
            pm_lock(&g->lk);
            g->presence_ns = plat_ns();
            if (r.status >= 200 && r.status < 300) strcpy(g->presence_sent, body);
            pm_unlock(&g->lk);
        }
        pm_lock(&g->lk);
    }
}
static void worker_start(void) {
    HleLinkSol* g = &g_hle.linksol;
    int start;
    pm_lock(&g->lk);
    start = !g->worker;
    g->worker = 1;
    pm_unlock(&g->lk);
    if (start && plat_thread(worker, NULL, 0)) {
        WARN("LinkSol: no thread for the friend list and the presence\n");
        pm_lock(&g->lk);
        g->worker = 0;
        pm_unlock(&g->lk);
    }
}

/* ============================================================ friends */
u32 linksol_friends(LinkSolFriend* out, u32 max, int wait_ms) {
    HleLinkSol* g = &g_hle.linksol;
    u32 n;
    if (!g->on) return 0;
    pm_lock(&g->lk);
    if (!g->want_friends) {
        g->want_friends = 1;
        pc_broadcast(&g->cv);
    }
    if (wait_ms > 0 && !g->have_friends && !g->warm_waited) {
        u64 before = g->fetches, deadline = plat_ns() + (u64)wait_ms * 1000000u;
        g->warm_waited = 1;
        while (g->fetches == before && plat_ns() < deadline) pc_wait(&g->cv, &g->lk, (i64)(deadline - plat_ns()));
    }
    n = g->friend_count < max ? g->friend_count : max;
    memcpy(out, g->friends, n * sizeof *out);
    pm_unlock(&g->lk);
    return n;
}
u32 linksol_friend_image(u64 nsa_id, void* out, u32 size, int wait_ms) {
    HleLinkSol* g = &g_hle.linksol;
    u64 deadline = plat_ns() + (u64)(wait_ms > 0 ? wait_ms : 0) * 1000000u;
    u32 got = 0;
    int i, slot = -1;
    if (!g->on) return 0;
    pm_lock(&g->lk);
    for (i = 0; i < LINKSOL_IMAGES_MAX && slot < 0; i++)
        if (g->images[i].state && g->images[i].nsa_id == nsa_id) slot = i;
    if (slot < 0) { /* a free slot, else the first one's, its picture let go */
        for (i = 0; i < LINKSOL_IMAGES_MAX && slot < 0; i++)
            if (!g->images[i].state) slot = i;
        if (slot < 0) {
            slot = (int)(nsa_id % LINKSOL_IMAGES_MAX);
            if (g->images[slot].state == 1) slot = -1; /* a download in progress keeps its slot */
        }
        if (slot >= 0) {
            free(g->images[slot].jpeg);
            memset(&g->images[slot], 0, sizeof g->images[slot]);
            g->images[slot].nsa_id = nsa_id;
            g->images[slot].state = 1;
            pc_broadcast(&g->cv);
        }
    }
    while (slot >= 0 && g->images[slot].state == 1 && g->images[slot].nsa_id == nsa_id && plat_ns() < deadline)
        pc_wait(&g->cv, &g->lk, (i64)(deadline - plat_ns()));
    if (slot >= 0 && g->images[slot].state == 2 && g->images[slot].nsa_id == nsa_id && g->images[slot].size <= size) {
        got = g->images[slot].size;
        memcpy(out, g->images[slot].jpeg, got);
    }
    pm_unlock(&g->lk);
    return got;
}
void linksol_presence(u32 status, u64 title_id, const u8* field, size_t field_size) {
    HleLinkSol* g = &g_hle.linksol;
    char encoded[4 * ((LINKSOL_FIELD_MAX + 2) / 3) + 1], app[17] = "";
    /* a running game is what the console's presence calls playing: the status it sets can still read online */
    const char* state = status == 2 || (status == 1 && title_id) ? "PLAYING" : status == 1 ? "ONLINE" : "OFFLINE";
    if (!g->on) return;
    if (field_size > LINKSOL_FIELD_MAX) field_size = LINKSOL_FIELD_MAX;
    while (field_size && !field[field_size - 1]) field_size--; /* the storage's unused end, not data */
    EVP_EncodeBlock((unsigned char*)encoded, field, (int)field_size);
    if (title_id) snprintf(app, sizeof app, "%016llx", (unsigned long long)title_id);
    pm_lock(&g->lk);
    snprintf(g->presence, sizeof g->presence, "{\"state\":\"%s\",\"appId\":\"%s\",\"appField\":\"%s\"}", state, app,
             encoded);
    pc_broadcast(&g->cv);
    pm_unlock(&g->lk);
}
