// SPDX-License-Identifier: MIT
// Online play from a plugin, two extensions of the native plugin API (nx_plugin.h):
//
//   const NxOnlineApi *online = api->extension(api, NX_ONLINE_NAME, NX_ONLINE_VERSION);
//   const NxDeliveryApi *delivery = api->extension(api, NX_DELIVERY_NAME, NX_DELIVERY_VERSION);
//
// A plugin that provides "online" stands in for the console's account and network: it says who the player is, which
// token the game signs in with, where each of the console's host names leads, which certificate authority answers there,
// and who the player's friends are. The runtime names no network of its own here. Without a provider it does what it did
// before. One provider at a time: the first plugin that asks is it.
//
// The runtime calls a provider on the game's threads, often and several at once. Answer at once from what you know, do
// the waiting on a thread of your own, and never call guest code from here.
#ifndef NX_ONLINE_H
#define NX_ONLINE_H

#include "nx_plugin.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_ONLINE_NAME "online"
#define NX_ONLINE_VERSION 1
#define NX_DELIVERY_NAME "delivery"
#define NX_DELIVERY_VERSION 1

#define NX_ONLINE_NAME_MAX 33  // a console name with its 0 at the end
#define NX_ONLINE_FRIENDS_MAX 300

typedef struct NxOnlinePlayer {
    uint32_t online;                // not 0: signed in, and the game may go online now
    uint32_t reserved;
    uint64_t account;               // the network account's id, not 0 when online
    char name[NX_ONLINE_NAME_MAX];  // UTF-8. "" leaves the name to the runtime
} NxOnlinePlayer;

typedef struct NxOnlineFriend {
    uint64_t account;
    uint32_t state;     // 0 offline, 1 online, 2 playing this game
    uint32_t favorite;  // 0 or 1
    char name[NX_ONLINE_NAME_MAX];
} NxOnlineFriend;

// Every entry but `player`, `id_token` and `route` may be null.
typedef struct NxOnlineProvider {
    uint32_t size;  // sizeof(NxOnlineProvider) of the plugin
    uint32_t reserved;
    void *user;     // handed to every entry

    // Who plays. 1 when *out is filled, 0 when nobody is known yet.
    int (*player)(void *user, NxOnlinePlayer *out);
    // The token the game signs in with, without a 0 at the end. Returns its length, 0 when there is none; writes nothing
    // when it is longer than cap.
    size_t (*id_token)(void *user, char *out, size_t cap);
    // Where `host` leads. `port` is what the game asked for, 0 when it did not say (a name looked up by itself, the NAT
    // check's among them). 1: *to_host (a name or an IPv4 address, cut to cap) and *to_port are the answer; a port of 0
    // keeps the game's own. 0: this name leads nowhere.
    int (*route)(void *user, const char *host, uint16_t port, char *to_host, size_t cap, uint16_t *to_port);
    // The certificate authority behind those hosts, one X.509 certificate in DER. Same rules as id_token. The game trusts
    // it beside the runtime's own. Without one, only hosts with a certificate of a public authority can be reached.
    size_t (*authority)(void *user, uint8_t *out, size_t cap);
    // The player's friends: how many were written, at most cap. -1 when the list is not known.
    int (*friends)(void *user, NxOnlineFriend *out, int cap);
} NxOnlineProvider;

typedef struct NxOnlineApi {
    uint32_t size;  // sizeof(NxOnlineApi) of the runtime
    uint32_t version;
    // Only from nx_plugin_init, and it holds only when that returns 0. *provider is copied. 1 done, 0 refused.
    int (*provide)(const NxPluginApi *api, const NxOnlineProvider *provider);
} NxOnlineApi;

typedef struct NxDeliveryApi {
    uint32_t size;  // sizeof(NxDeliveryApi) of the runtime
    uint32_t version;
    // The folder (UTF-8) the game's downloaded news and data come from: one folder in it for each of the console's
    // delivery directories. Read each time the game asks, so it can be filled later. Only from nx_plugin_init. 1 done.
    int (*provide)(const NxPluginApi *api, const char *folder);
} NxDeliveryApi;

#ifdef __cplusplus
}
#endif

#endif
