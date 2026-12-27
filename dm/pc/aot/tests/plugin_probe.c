// SPDX-License-Identifier: GPL-3.0-or-later
// The plugin that plugin_test.cpp loads: uses every entry of the tables. Built twice, the second time with
// PROBE_DECLINES: that one registers the same things and then declines, so nothing of it may be left.
#include <nx/nx_online.h>

#include <string.h>

static const NxPluginApi *api;
static uint64_t pointer_original;

// Each hook adds a digit of its own to the result, so the test sees which ran.
static void over_service(NxCpu *c) { c->x[0] = api->call_original(c, "probe_service") + 1000; }
static void over_import(NxCpu *c) { c->x[0] = api->call_original(c, "probe_import") + 2000; }
static void over_replace(NxCpu *c) { c->x[0] = 3000; }
static void over_pointer(NxCpu *c) { c->x[0] = api->call(c, pointer_original, 1, c->x[0]) + 5000; }

// Calls a guest function that ends its thread: a plugin has to return at once.
static void over_throws(NxCpu *c) {
    api->call_original(c, "probe_throws");
    if (api->unwinding(c)) return;
    c->x[0] = 0xBAD;
}

static int loaded_ok;
static void on_game_loaded(void *user) {
    const uint64_t base = api->module_base("main");
    uint64_t unused = 0;
    loaded_ok = user == &loaded_ok && base && !api->module_base("nowhere") &&
                api->guest_symbol("probe_import") == base + 0x20 && !api->guest_symbol("nowhere") &&
                api->override_address(base + 0x40, over_pointer, &pointer_original) &&
                !api->override_address(base + 0x44, over_pointer, &unused) &&  // inside a function
                !api->override_address(0x1000, over_pointer, &unused) &&       // in no module
                !api->override_symbol("too_late", over_import);
}

static void on_guest_frame(NxCpu *c, uint64_t frame, void *user) {
    (void)user;
    const float in[4] = {1.5f, 2.5f, 3.5f, 4.5f};
    float out[4] = {0};
    c->x[1] = frame == 0 && api->current_cpu() == c && api->vreg_set(c, 3, in) && api->vreg_get(c, 3, out) &&
              !memcmp(in, out, sizeof in) && !api->vreg_get(c, 32, out);
    const uint64_t sp = api->sp_get(c);
    api->sp_set(c, sp - 32);
    c->x[1] = c->x[1] && sp == 0x5000 && api->sp_get(c) == sp - 32;
    api->sp_set(c, sp);
}

static void on_exit_game(void *user) {
    (void)user;
    char runs[8] = "";
    api->setting_get(api, "exits", runs, sizeof runs);
    api->setting_set(api, "exits", runs[0] ? "again" : "once");
}

static int identity_ok(void) {
    return api->size == sizeof *api && api->version == NX_PLUGIN_API_VERSION && api->game_id[0] &&
           !strcmp(api->game_version, "1.2.3") && api->program_id == 0x0100ull && api->mod_name[0] &&
           strstr(api->mod_dir, "/mods/") && api->data_dir[0];
}

static int settings_ok(void) {
    char v[4] = "";
    return !api->setting_get(api, "a", v, sizeof v) && api->setting_set(api, "a", "long value") &&
           api->setting_get(api, "a", v, sizeof v) && !strcmp(v, "lon") && api->setting_set(api, "a", NULL) &&
           !api->setting_get(api, "a", v, sizeof v) && !api->setting_set(api, "a=b", "1") &&
           !api->setting_set(api, "a", "two\nlines");
}

static int memory_ok(void) {
    const uint64_t a = api->guest_alloc(100);
    if (!a || (a & 0xFFF) || api->guest_alloc(0) || api->guest_alloc((size_t)1 << 40)) return 0;
    unsigned char *p = nx_guest_ptr(api, a);
    if (p[0] || p[99]) return 0;
    memset(p, 1, 100);
    return 1;
}

// ---- online play: signed in from the second question on, as after a sign-in that took a while
static int asked;
static int player(void *user, NxOnlinePlayer *out) {
    out->online = user == &asked && asked++ > 0;
    out->account = 0x1122334455667788ull;
    strcpy(out->name, "Probe");
    return 1;
}
static size_t id_token(void *user, char *out, size_t cap) {
    (void)user;
    if (cap < 5) return 5;
    memcpy(out, "token", 5);
    return 5;
}
static int route(void *user, const char *host, uint16_t port, char *to_host, size_t cap, uint16_t *to_port) {
    (void)user;
    if (cap < 32 || strstr(host, "refused")) return 0;
    strcpy(to_host, strstr(host, "bad") ? "no spaces here" : "lobby.example.net");
    *to_port = port == 443 ? 8905 : 0;
    return 1;
}
static size_t authority(void *user, uint8_t *out, size_t cap) {
    (void)user;
    if (cap >= 3) memcpy(out, "DER", 3);
    return 3;
}
static int friends(void *user, NxOnlineFriend *out, int cap) {
    (void)user;
    if (cap < 1) return 0;
    out[0].account = 42;
    out[0].state = 2;
    strcpy(out[0].name, "Friend");
    return 1;
}

static int online_ok(void) {
    const NxOnlineApi *online = api->extension(api, NX_ONLINE_NAME, NX_ONLINE_VERSION);
    const NxDeliveryApi *delivery = api->extension(api, NX_DELIVERY_NAME, NX_DELIVERY_VERSION);
    NxOnlineProvider p = {sizeof p, 0, &asked, player, id_token, NULL, authority, friends};
    if (!online || !delivery || api->extension(api, NX_ONLINE_NAME, 99) || api->extension(api, "none", 1)) return 0;
    if (online->provide(api, &p)) return 0;  // without a route
    p.route = route;
    return online->provide(api, &p) && delivery->provide(api, api->mod_dir);
}

NX_PLUGIN_EXPORT int nx_plugin_init(const NxPluginApi *table, const char **message) {
    api = table;
    int ok = api->override_symbol("probe_service", over_service) && api->override_symbol("probe_import", over_import) &&
             api->override_symbol("probe_replace", over_replace) && api->override_symbol("probe_throws", over_throws) &&
             api->override_symbol("probe_unknown", over_replace) && !api->override_symbol("", over_service) &&
             !api->override_symbol("x", NULL) && api->on_game_loaded(on_game_loaded, &loaded_ok) &&
             api->on_guest_frame(on_guest_frame, NULL) && api->on_exit(on_exit_game, NULL) && online_ok();
#ifdef PROBE_DECLINES
    ok = ok && api->override_symbol("probe_declined", over_replace);
    *message = "declined on purpose";
    return ok ? 1 : 2;
#endif
    ok = ok && identity_ok() && settings_ok() && memory_ok() && !api->module_base("main") && !api->current_cpu();
    api->log(api, "%s", ok ? "init ok" : "init failed");
    api->notice("probe");
    if (!ok) *message = "a check in nx_plugin_init failed";
    return !ok;
}

// Read by the test at the end.
NX_PLUGIN_EXPORT int probe_result(void) { return loaded_ok; }
