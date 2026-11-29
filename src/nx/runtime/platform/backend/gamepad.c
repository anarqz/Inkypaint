/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/runtime/platform/gamepad.h"
#include "nx/runtime/options.h"
#include "nx/runtime/main.h"
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/platform/connect.h"
#include "nx/runtime/platform/overlay.h"
#include "nx/runtime/pause.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/ui.h"
#include "common/utilities/common.h"
#include "common/platform/time.h"
#include "common/utilities/pad_sdl.h"
#include <SDL3/SDL.h>
#if (defined(__FreeBSD__) || defined(__linux__)) && !defined(__ANDROID__)
#include <dirent.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SDL_Gamepad* g_pads[SNX_GAMEPADS];
/* each pad's sensor readings since the game's last sample (gamepad_sensor_event) */
typedef struct {
    float sum[3];
    int n;
} SensorSum;
enum { SUM_MAIN, SUM_LEFT, SUM_RIGHT, SUM_SENSORS };
static SensorSum g_accel_sum[SNX_GAMEPADS][SUM_SENSORS], g_gyro_sum[SNX_GAMEPADS][SUM_SENSORS];
static char g_names[SNX_GAMEPADS][64]; /* theirs, for the game's menu, which the renderer draws on its thread */
static int g_labels[SNX_GAMEPADS][4], g_symmetric[SNX_GAMEPADS]; /* and how its button map screen draws them */
static struct { int menu; unsigned blocked[SNX_GAMEPADS]; } g_menu_layout;
static unsigned g_held[SNX_GAMEPADS]; /* the controls each holds, a bit each, as last polled */
static int g_left_type[SNX_GAMEPADS]; /* gamepad_assign=1: the type of the pad a player is kept for (connect.h) */
static int g_console_paused;          /* gamepad_assign=1: the game paused for a controller that left */
#define UNSET SNX_PAD_UNSET
/* what the settings' maps read into (their values in g_settings) */
static SnxGamepadConfig g_cfg = {
    {{UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET}}};

/* SDL drops a gamepad's presses while no window of the program has the focus, unless told otherwise; set before it
   starts its gamepads (the .ini is read first), and at once on a change */
void gamepad_background_set(const IniOpt* o, const char* v) {
    (void)o;
    (void)v;
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, g_settings.background_input ? "1" : "0");
}
/* SDL decides whether two Joy-Cons form one gamepad when its joystick subsystem starts. */
void gamepad_joycon_pair_set(const IniOpt* o, const char* v) {
    (void)o;
    (void)v;
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS, g_settings.pair_joy_cons ? "1" : "0");
}
/* a map that cannot be read: the word that cannot, and the map that stays, as the .ini writes it (whose of, when it is
   another key's) */
static void say_map_kept(const char* key, const char* word, const char* of, const SnxPadMap* kept) {
    char text[256];
    snx_pad_map_write(kept, text, sizeof text);
    WARN("settings: %s's \"%s\" is not a control and the button it sends (south:B): it keeps %s\"%s\"%s\n", key, word,
         of, text, text[0] ? "" : ", each control sending the button in its place");
}
/* the player's map: what it does not name sends the button in its place. One that cannot be read is said, and changes
   nothing */
void gamepad_map_set(const IniOpt* o, const char* v) {
    SnxPadMap map;
    char word[64];
    (void)o;
    snx_pad_map_unset(&map);
    if (snx_pad_map_read(&map, v, word, sizeof word))
        say_map_kept("gamepad_map", word, "", &g_cfg.own);
    else
        g_cfg.own = map;
}
/* the players' own (gamepad.h), from their keys gamepad_p<N>_...: which player a key is */
#define PLAYER_DEFAULT                                                                                                 \
    {                                                                                                                  \
        0, {                                                                                                           \
            {                                                                                                          \
                UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET, UNSET,      \
                    UNSET, UNSET                                                                                       \
            }                                                                                                          \
        }                                                                                                              \
    }
static SnxPlayerConfig g_players[SNX_GAMEPADS] = {PLAYER_DEFAULT, PLAYER_DEFAULT, PLAYER_DEFAULT, PLAYER_DEFAULT,
                                                  PLAYER_DEFAULT, PLAYER_DEFAULT, PLAYER_DEFAULT, PLAYER_DEFAULT};
static int player_of(const IniOpt* o) { return o->key[sizeof "gamepad_p" - 1] - '1'; }
typedef char players_counted[sizeof g_settings.player_connected / sizeof *g_settings.player_connected == SNX_GAMEPADS
                                 ? 1
                                 : -1];
/* a player's map, as gamepad_map's: none ("") is gamepad_map's; one that cannot be read is said, and changes nothing */
void gamepad_player_map_set(const IniOpt* o, const char* v) {
    SnxPlayerConfig* p = &g_players[player_of(o)];
    SnxPadMap map;
    char word[64];
    snx_pad_map_unset(&map);
    if (!v || !*v) {
        p->own = map;
        p->has_map = 0;
    } else if (snx_pad_map_read(&map, v, word, sizeof word))
        say_map_kept(o->key, word, p->has_map ? "" : "gamepad_map's ", p->has_map ? &p->own : &g_cfg.own);
    else {
        p->own = map;
        p->has_map = 1;
    }
}
SnxPlayerConfig* gamepad_player(int player) { return player >= 0 && player < SNX_GAMEPADS ? &g_players[player] : NULL; }
int gamepad_player_seen(int slot) { return !slot || (slot > 0 && slot < SNX_GAMEPADS && g_settings.player_connected[slot]); }
int gamepad_player_kind(int slot, int kind) {
    return slot >= 0 && slot < SNX_GAMEPADS && g_settings.player_type[slot] ? g_settings.player_type[slot] - 1 : kind;
}
int gamepad_ini(const char* key, const char* value) {
    const IniOpt* o = ini_find(g_gamepad_ini, key);
    if (!o) o = ini_find(g_gamepad_map_ini, key);
    if (!o) o = ini_find(g_gamepad_players_ini, key);
    if (o) ini_read(o, value);
    return o != NULL;
}
SnxGamepadConfig* gamepad_config(void) { return &g_cfg; }
void gamepad_store(const int* setting) {
    const IniOpt* o;
    char v[16];
    int t;
    for (t = 0; t < 2; t++) /* every player's, then each player's own */
        for (o = t ? g_gamepad_players_ini : g_gamepad_ini; o->key; o++)
            if (o->var == setting) {
                ini_format(o, v, sizeof v);
                ini_set(o->key, v);
                if (o->set) o->set(o, v);
            }
}
void gamepad_store_player_map(int player) {
    char key[32], text[SNX_PAD_MAP_TEXT];
    if (player < 0 || player >= SNX_GAMEPADS) return;
    snprintf(key, sizeof key, "gamepad_p%d_map", player + 1);
    snx_pad_map_write(&g_players[player].own, text, sizeof text);
    ini_set(key, text);
}
void gamepad_store_map(void) {
    char text[SNX_PAD_MAP_TEXT];
    snx_pad_map_write(&g_cfg.own, text, sizeof text);
    ini_set("gamepad_map", text);
}
int gamepad_layout(int i, int labels[4], int* symmetric) {
    int k, c;
    for (k = 0; k < SNX_GAMEPADS; k++)
        if (g_names[k][0] && !i--) {
            for (c = 0; c < 4; c++) labels[c] = g_labels[k][c];
            *symmetric = g_symmetric[k];
            return 1;
        }
    return 0;
}
unsigned gamepad_held(int i) {
    unsigned held = 0;
    int k;
    for (k = 0; k < SNX_GAMEPADS; k++)
        if (i < 0)
            held |= __atomic_load_n(&g_held[k], __ATOMIC_RELAXED);
        else if (g_names[k][0] && !i--)
            return __atomic_load_n(&g_held[k], __ATOMIC_RELAXED);
    return held;
}
const char* gamepad_name(int i) {
    int k;
    for (k = 0; k < SNX_GAMEPADS; k++)
        if (g_names[k][0] && !i--) return g_names[k];
    return NULL;
}
int gamepad_of_player(int slot) {
    int k, i = 0;
    if (slot < 0 || slot >= SNX_GAMEPADS || !g_names[slot][0]) return -1;
    for (k = 0; k < slot; k++) i += g_names[k][0] != 0;
    return i;
}

/* the lines of snx_pad_motion_enable (pad_sdl.c), which turns a pad's motion sensors on */
static void say_motion(int warn, const char* line) {
    if (warn)
        WARN("input: %s\n", line);
    else
        LOG("input: %s\n", line);
}
/* Steam Input. A game that Steam starts gets SDL_GAMECONTROLLER_IGNORE_DEVICES, the vendor and product ids of the
   controllers that Steam reads itself, and sees Steam's virtual gamepad in their place. That pad has no motion
   sensors, so the gyro did nothing under Steam. gamepad_steam_reveal clears the list before SDL starts. Each player
   still plays on Steam's pad, so Steam's remaps apply and no press is read twice. A listed controller is opened for
   its gyro and accelerometer only (g_behind), and the player on the Steam pad in front of it reads them. Steam turns
   a controller's gyro off (its reports then hold zeros) while the game's Steam layout binds nothing to the gyro */
#define STEAM_LISTED_MAX 32
static u16 g_steam_listed[STEAM_LISTED_MAX][2]; /* vendor, product */
static int g_steam_listed_n;
static SDL_Gamepad* g_behind[SNX_GAMEPADS];
void gamepad_steam_reveal(void) {
    const char* at = getenv(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES);
    char* end;
    while (at && *at && g_steam_listed_n < STEAM_LISTED_MAX) { /* "0x28DE/0x1102,0x28DE/0x1142,..." */
        unsigned long vendor = strtoul(at, &end, 0), product;
        if (end == at || *end != '/') break;
        at = end + 1;
        product = strtoul(at, &end, 0);
        if (end == at || vendor > 0xffff || product > 0xffff) break;
        g_steam_listed[g_steam_listed_n][0] = (u16)vendor;
        g_steam_listed[g_steam_listed_n][1] = (u16)product;
        g_steam_listed_n++;
        at = end + strspn(end, ", ");
    }
    if (!g_steam_listed_n) return;
    SDL_SetHintWithPriority(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, "", SDL_HINT_OVERRIDE);
    LOG("input: Steam Input hides %d controller type(s) from the game: they are opened for their motion sensors "
        "only, behind Steam's virtual gamepad\n",
        g_steam_listed_n);
}
/* the ids of the device itself: SDL reports a Steam pad's vendor and product as those of the controller behind it,
   and only the GUID keeps the pad's own */
static void own_ids(SDL_JoystickID id, u16* vendor, u16* product) {
    SDL_GetJoystickGUIDInfo(SDL_GetJoystickGUIDForID(id), vendor, product, NULL, NULL);
}
/* Steam's virtual gamepad, by the ids that SDL tells it by (SDL_IsJoystickSteamVirtualGamepad): 28de:11ff, and on
   macOS an Xbox 360 wired pad (045e:028e) of version 0 */
static int steam_pad(SDL_JoystickID id) {
    u16 vendor, product, version;
    SDL_GetJoystickGUIDInfo(SDL_GetJoystickGUIDForID(id), &vendor, &product, &version, NULL);
#ifdef __APPLE__
    if (vendor == 0x045e && product == 0x028e && version == 0) return 1;
#endif
    return (vendor == 0x28de && product == 0x11ff) ||
           (vendor && (vendor != SDL_GetJoystickVendorForID(id) || product != SDL_GetJoystickProductForID(id)));
}
static int steam_listed(SDL_JoystickID id) {
    u16 vendor, product;
    int i;
    own_ids(id, &vendor, &product);
    for (i = 0; i < g_steam_listed_n; i++)
        if (g_steam_listed[i][0] == vendor && g_steam_listed[i][1] == product) return 1;
    return 0;
}
/* the controller behind a player's Steam pad: the k-th listed one with the ids that the k-th such pad reports, else
   the k-th listed one */
static SDL_Gamepad* behind(int slot) {
    SDL_Gamepad* g = slot >= 0 && slot < SNX_GAMEPADS ? g_pads[slot] : NULL;
    u16 vendor, product, v, p;
    int i, k = 0, any = 0, pass;
    if (!g || !g_steam_listed_n || !steam_pad(SDL_GetGamepadID(g))) return NULL;
    vendor = SDL_GetGamepadVendor(g);
    product = SDL_GetGamepadProduct(g);
    for (i = 0; i < slot; i++)
        if (g_pads[i] && steam_pad(SDL_GetGamepadID(g_pads[i]))) {
            any++;
            k += SDL_GetGamepadVendor(g_pads[i]) == vendor && SDL_GetGamepadProduct(g_pads[i]) == product;
        }
    for (pass = 0; pass < 2; pass++) {
        int left = pass ? any : k;
        for (i = 0; i < SNX_GAMEPADS; i++) {
            if (!g_behind[i]) continue;
            own_ids(SDL_GetGamepadID(g_behind[i]), &v, &p);
            if ((pass || (v == vendor && p == product)) && left-- == 0) return g_behind[i];
        }
    }
    return NULL;
}
/* a listed controller, for its sensors */
static void open_behind(SDL_JoystickID id) {
    u16 vendor, product;
    int i;
    for (i = 0; i < SNX_GAMEPADS && g_behind[i]; i++) continue;
    if (i == SNX_GAMEPADS) return;
    if (!(g_behind[i] = SDL_OpenGamepad(id))) {
        WARN("input: cannot open %s behind Steam Input for its motion sensors: %s\n",
             SDL_GetGamepadNameForID(id) ? SDL_GetGamepadNameForID(id) : "a controller", SDL_GetError());
        return;
    }
    own_ids(id, &vendor, &product);
    LOG("input: motion from %s (%04x:%04x), the controller behind Steam Input's virtual gamepad. Its buttons come "
        "from Steam's pad. Without a gyro binding in the game's Steam layout, Steam sends its gyro as zeros\n",
        SDL_GetGamepadName(g_behind[i]) ? SDL_GetGamepadName(g_behind[i]) : "a controller", vendor, product);
    snx_pad_motion_enable(g_behind[i], say_motion);
}
int gamepad_motion_only(u32 id) {
    int i;
    for (i = 0; i < SNX_GAMEPADS; i++)
        if (g_behind[i] && SDL_GetGamepadID(g_behind[i]) == id) return 1;
    return 0;
}
static int is_open(SDL_JoystickID id) {
    int i;
    for (i = 0; i < SNX_GAMEPADS; i++)
        if ((g_pads[i] && SDL_GetGamepadID(g_pads[i]) == id) || (g_behind[i] && SDL_GetGamepadID(g_behind[i]) == id))
            return 1;
    return 0;
}
/* SDL reads SDL_GAMECONTROLLERCONFIG_FILE during initialization. Without that override, load the user's mappings
   from the same configuration directory as the game's .ini. Mapping a connected joystick raises GAMEPAD_ADDED. */
static void load_mappings(void) {
    char* folder;
    char* path;
    int count;
    const char* override = SDL_GetHint(SDL_HINT_GAMECONTROLLERCONFIG_FILE);
    if (override && *override) {
        LOG("input: SDL mappings from %s\n", override);
        return;
    }
    /* the launcher's, beside its settings.ini: one mapping database for every game it opens */
    {
        char* launcher = backend_launcher_folder();
        folder = launcher ? snx_menu_dir(launcher, SNX_USER_CONFIG) : NULL;
        free(launcher);
    }
    path = folder ? snx_path_join(folder, "gamecontrollerdb.txt") : NULL;
    if (!path) path = snx_path_join(g_confdir, "gamecontrollerdb.txt");
    if (!path || !snx_is_file(path)) {
        free(path);
        goto done;
    }
    count = SDL_AddGamepadMappingsFromFile(path);
    if (count < 0)
        WARN("input: cannot read SDL mappings from %s: %s\n", path, SDL_GetError());
    else
        LOG("input: loaded %d SDL mappings from %s\n", count, path);
    free(path);
done:
    free(folder);
}
/* the device nodes SDL's joystick backends read on this system, and the one a kernel driver made instead: said when
   SDL sees no joystick at all. On FreeBSD and Linux SDL reads the pads itself, an Xbox pad's own protocol over HIDAPI
   and libusb: a pad a kernel driver claimed (xb360gp, hgame, webcamd) is left only as /dev/input/event*, which on
   FreeBSD those backends do not open */
static void say_hosts(void) {
#if (defined(__FreeBSD__) || defined(__linux__)) && !defined(__ANDROID__)
    struct dirent* d;
    DIR* dir;
    int uhid = 0, event = 0, stick = 0;
    dir = opendir("/dev");
    while (dir && (d = readdir(dir))) uhid += !SDL_strncmp(d->d_name, "uhid", 4);
    if (dir) closedir(dir);
    dir = opendir("/dev/input");
    while (dir && (d = readdir(dir))) {
        event += !SDL_strncmp(d->d_name, "event", 5);
        stick += !SDL_strncmp(d->d_name, "js", 2);
    }
    if (dir) closedir(dir);
    LOG("input: /dev has %d uhid node(s); /dev/input has %d event and %d joystick node(s)\n", uhid, event, stick);
#ifdef __FreeBSD__
    if (event && !uhid)
        LOG("input: the pads sit behind a kernel driver (/dev/input/event*), which SDL cannot read: unload it "
            "(xb360gp, hgame or webcamd) and leave the pad to SDL's HIDAPI over libusb\n");
    else if (!event && !uhid)
        LOG("input: no /dev/uhid and no /dev/input/event node: the pad's driver has not attached, and an Xbox pad is "
            "read over HIDAPI and libusb (devel/libusb installed, /dev/usb readable)\n");
#endif
#endif
}
void gamepad_detect(u32 id) {
    const char* name = SDL_GetJoystickNameForID(id);
    char guid[33];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof guid);
    if (SDL_IsGamepad(id)) {
        gamepad_open(id);
    } else {
        const char* path = SDL_GetJoystickPathForID(id);
        LOG("input: joystick %s (id %lu, GUID %s, at %s) has no SDL gamepad mapping; add one to gamecontrollerdb.txt\n",
            name ? name : "Unknown", (unsigned long)id, guid, path && *path ? path : "an unknown path");
    }
}
void gamepad_scan(void) {
    SDL_JoystickID* ids;
    int i, n = 0;
    load_mappings();
    ids = SDL_GetJoysticks(&n);
    if (!ids || !n) { /* SDL answers with an empty list, not NULL, when it sees no joystick */
        LOG("input: no SDL joysticks detected\n");
        say_hosts();
        SDL_free(ids);
        return;
    }
    for (i = 0; i < n; i++) gamepad_detect(ids[i]);
    SDL_free(ids);
}
/* the slot a pad takes: the player that names it its controller, else the first that takes the next one; -1 for none
   (snx_pad_slot, which the launcher's button map takes a player's pad by too) */
static int slot_for(u32 id) {
    char want[33], one[33];
    const char* players[SNX_GAMEPADS];
    unsigned taken = 0;
    int i, alike = 0;
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), want, sizeof want);
    for (i = 0; i < SNX_GAMEPADS; i++) {
        players[i] = g_settings.player_controller[i];
        if (g_pads[i]) {
            taken |= 1u << i;
            SDL_GUIDToString(SDL_GetJoystickGUIDForID(SDL_GetGamepadID(g_pads[i])), one, sizeof one);
            alike += !SDL_strcasecmp(one, want);
        }
    }
    return snx_pad_slot(want, alike, players, SNX_GAMEPADS, taken);
}
/* who a controller is, for connect.h: its serial, else its GUID (two alike without one are told apart by when they
   come back) */
static void who_of(SDL_Gamepad* g, char* out, size_t n) {
    const char* serial = SDL_GetGamepadSerial(g);
    char guid[33];
    if (serial && *serial) {
        snprintf(out, n, "serial:%s", serial);
        return;
    }
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(SDL_GetGamepadID(g)), guid, sizeof guid);
    snprintf(out, n, "guid:%s", guid);
}
static unsigned busy(void) {
    unsigned b = 0;
    int i;
    for (i = 0; i < SNX_GAMEPADS; i++) b |= (unsigned)(g_pads[i] != NULL) << i;
    return b;
}
void gamepad_open(u32 id) {
    int i;
    char guid[33];
    if (is_open(id)) return;
    if (g_steam_listed_n && steam_listed(id)) {
        open_behind(id);
        return;
    }
    if (g_settings.controller_assignment) { /* as a console's: opened first, as its serial says who it is */
        SDL_Gamepad* g = SDL_OpenGamepad(id);
        char who[64];
        if (!g) {
            WARN("input: cannot open SDL gamepad %s (id %lu): %s\n",
                 SDL_GetGamepadNameForID(id) ? SDL_GetGamepadNameForID(id) : "Unknown", (unsigned long)id,
                 SDL_GetError());
            return;
        }
        who_of(g, who, sizeof who);
        i = connect_join(who, busy(), plat_ns());
        if (i < 0) {
            LOG("input: %s waits: the eight players are taken, or kept for controllers that left\n",
                SDL_GetGamepadName(g) ? SDL_GetGamepadName(g) : "Gamepad");
            SDL_CloseGamepad(g);
            return;
        }
        g_pads[i] = g;
    } else {
        i = slot_for(id);
        if (i < 0) {
            LOG("input: %s takes no player: every free one names another controller\n", SDL_GetGamepadNameForID(id));
            return;
        }
        g_pads[i] = SDL_OpenGamepad(id);
    }
    if (!g_pads[i]) {
        WARN("input: cannot open SDL gamepad %s (id %lu): %s\n",
             SDL_GetGamepadNameForID(id) ? SDL_GetGamepadNameForID(id) : "Unknown", (unsigned long)id, SDL_GetError());
        return;
    }
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof guid);
    LOG("input: gamepad %s (id %lu, GUID %s, %s)\n", SDL_GetGamepadName(g_pads[i]), (unsigned long)id, guid,
        SDL_GetGamepadStringForType(SDL_GetGamepadType(g_pads[i])));
    {
        SDL_Joystick* stick = SDL_GetGamepadJoystick(g_pads[i]);
        char* mapping = SDL_GetGamepadMapping(g_pads[i]);
        LOG("input: device path %s, %d axes, %d buttons, mapping %s\n",
            SDL_GetGamepadPath(g_pads[i]) ? SDL_GetGamepadPath(g_pads[i]) : "unknown",
            stick ? SDL_GetNumJoystickAxes(stick) : 0, stick ? SDL_GetNumJoystickButtons(stick) : 0,
            mapping ? mapping : "unavailable");
        SDL_free(mapping);
    }
    snx_pad_motion_enable(g_pads[i], say_motion);
    ui_lock();
    snprintf(g_names[i], sizeof g_names[i], "%s",
             SDL_GetGamepadName(g_pads[i]) ? SDL_GetGamepadName(g_pads[i]) : "Gamepad");
    snx_pad_labels(g_pads[i], g_labels[i]);
    g_symmetric[i] = snx_pad_symmetric(g_pads[i]);
    if (g_settings.controller_assignment) { /* as Eden's hints: which controller joined, and as which player */
        char said[96];
        snprintf(said, sizeof said, "P%d: %s joined", i + 1, g_names[i]);
        overlay_toast(said, plat_ns());
    }
    ui_unlock();
}
void gamepad_close(u32 id) {
    int i;
    for (i = 0; i < SNX_GAMEPADS; i++)
        if (g_behind[i] && SDL_GetGamepadID(g_behind[i]) == id) {
            SDL_CloseGamepad(g_behind[i]);
            g_behind[i] = NULL;
            return;
        }
    for (i = 0; i < SNX_GAMEPADS; i++)
        if (g_pads[i] && SDL_GetGamepadID(g_pads[i]) == id) {
            g_left_type[i] = SDL_GetGamepadType(g_pads[i]);
            SDL_CloseGamepad(g_pads[i]);
            g_pads[i] = NULL;
            g_menu_layout.blocked[i] = 0;
            memset(g_accel_sum[i], 0, sizeof g_accel_sum[i]);
            memset(g_gyro_sum[i], 0, sizeof g_gyro_sum[i]);
            ui_lock();
            if (g_settings.controller_assignment) { /* its player kept for it a while */
                char said[96];
                connect_leave(i, plat_ns());
                snprintf(said, sizeof said, "P%d: %s left", i + 1, g_names[i]);
                overlay_toast(said, plat_ns());
            }
            g_names[i][0] = 0;
            ui_unlock();
        }
    gamepad_open_waiting();
}
void gamepad_open_waiting(void) { /* a waiting pad takes a freed slot when all eight were taken */
    SDL_JoystickID* ids;
    int i, n = 0;
    ids = SDL_GetGamepads(&n);
    if (!ids) return;
    for (i = 0; i < n; i++) gamepad_open(ids[i]);
    SDL_free(ids);
}
int gamepad_slot_kept(int slot) { return g_settings.controller_assignment && connect_kept(slot, plat_ns()); }
int gamepad_slot_kept_type(int slot) {
    return slot >= 0 && slot < SNX_GAMEPADS ? g_left_type[slot] : SDL_GAMEPAD_TYPE_UNKNOWN;
}
void gamepad_console(int plus, u64 now_ns) {
    static int was; /* gamepad_assign at the last poll */
    char notice[OVERLAY_COLS_MAX + 1], who[64];
    unsigned freed;
    int what, pads = 0, i;
    u64 now = now_ns;
    if (g_settings.controller_assignment != was) { /* switched: the players as they are now, none kept */
        was = g_settings.controller_assignment;
        connect_reset();
        if (g_console_paused) {
            g_console_paused = 0;
            game_resume();
        }
        for (i = 0; i < SNX_GAMEPADS && was; i++)
            if (g_pads[i]) {
                who_of(g_pads[i], who, sizeof who);
                connect_held(i, who);
            }
    }
    if (!was) return;
    for (i = 0; i < SNX_GAMEPADS; i++) pads += g_pads[i] != NULL;
    what = connect_tick(now, !game_paused(), pads, plus, notice, sizeof notice, &freed);
    if (what == CONNECT_PAUSE && !g_console_paused) {
        LOG("input: paused, %s\n", notice);
        g_console_paused = !game_pause();
    } else if (what == CONNECT_RESUME && g_console_paused) {
        LOG("input: resumed%s%s\n", notice[0] ? ": " : ", the controllers are back", notice);
        g_console_paused = 0;
        game_resume();
    }
    if (notice[0]) { /* the pause's, kept while it lasts */
        ui_lock();
        overlay_toast(notice, now);
        ui_unlock();
    }
    if (freed) gamepad_open_waiting(); /* a player no longer kept: a waiting ninth takes it */
}

/* the dead zone as a circle (pad_map.h), the travel past it spread over the whole range, so the stick starts from
   nothing and still reaches the edge (a square gate's corner is past it) */
static void dz(i32* x, i32* y) {
    double sx = *x, sy = *y;
    snx_pad_dead_zone(&sx, &sy, g_settings.stick_dead_zone * 32767.0 / 100, 32767);
    *x = (i32)sx;
    *y = (i32)sy;
}
/* SDL's Y axes point down, the Switch's up */
static i32 up(i32 v) { return v == -32768 ? 32767 : -v; }

static void map_of(int slot, SnxPadMap* map);
/* 0: gameplay, 1: menu (AB/XY), 2: interaction guide (AB only). */
void gamepad_set_context(int menu, int interaction) {
    int next = g_settings.xbox_play_station_layout_in_menus ? (menu ? 1 : interaction ? 2 : 0) : 0;
    int previous = g_menu_layout.menu;
    SnxPadMap before[SNX_GAMEPADS];
    if (next == previous) return;
    for (int i = 0; i < SNX_GAMEPADS; i++)
        if (g_pads[i]) map_of(i, &before[i]);
    g_menu_layout.menu = next;
    for (int i = 0; i < SNX_GAMEPADS; i++)
        if (g_pads[i]) {
            SnxPadMap after;
            map_of(i, &after);
            for (int c = 0; c < SNX_PAD_CONTROLS; c++)
                if ((before[i].bit[c] != after.bit[c] || ((previous == 1 || next == 1) && c < 4)) &&
                    snx_pad_held(g_pads[i], c)) g_menu_layout.blocked[i] |= 1u << c;
        }
}
void gamepad_set_menu(int active) { gamepad_set_context(active, 0); }
int gamepad_active(void) {
    for (int i = 0; i < SNX_GAMEPADS; i++) {
        SDL_Gamepad* g = g_pads[i];
        if (!g) continue;
        for (int c = 0; c < SNX_PAD_CONTROLS; c++)
            if (snx_pad_held(g, c)) return 1;
        i32 x = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
        dz(&x, &y);
        if (x || y) return 1;
        x = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTX); y = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTY);
        dz(&x, &y);
        if (x || y) return 1;
    }
    return 0;
}

/* what each control of the pad in slot sends (-1: no player's): the button in its place, the map over that (its
   player's, else every player's), then A and B swapped as its player says, else as every player's */
static void map_of(int slot, SnxPadMap* map) {
    const SnxPlayerConfig* p = slot >= 0 && slot < SNX_GAMEPADS ? &g_players[slot] : NULL;
    int swap = p && g_settings.player_swap_a_b[slot] >= 0 ? g_settings.player_swap_a_b[slot] : g_settings.swap_a_b;
    snx_pad_map_sent(map, p && p->has_map ? &p->own : &g_cfg.own, g_menu_layout.menu || swap);
    if (g_menu_layout.menu == 1)
        for (int c = 0; c < SNX_PAD_CONTROLS; c++)
            if (map->bit[c] == 2 || map->bit[c] == 3) map->bit[c] = (signed char)(5 - map->bit[c]);
}
/* how strongly the pad in slot vibrates, in percent: its player's, else every player's */
static u32 strength(int slot) { return (u32)(g_settings.player_vibration[slot] >= 0 ? g_settings.player_vibration[slot] : g_settings.vibration); }
static int joycon_button_bit(int button, int right) {
    static const int LEFT_FACE[4] = {12, 15, 13, 14};
    static const int RIGHT_FACE[4] = {0, 2, 1, 3};
    if (button >= SDL_GAMEPAD_BUTTON_SOUTH && button <= SDL_GAMEPAD_BUTTON_NORTH)
        return right ? RIGHT_FACE[button] : LEFT_FACE[button];
    if (button == SDL_GAMEPAD_BUTTON_START) return right ? 10 : 11;
    if (button == SDL_GAMEPAD_BUTTON_LEFT_STICK) return right ? 5 : 4;
    if (button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) return right ? 26 : 24;
    if (button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) return right ? 27 : 25;
    if (button == (right ? SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1 : SDL_GAMEPAD_BUTTON_LEFT_PADDLE1)) return right ? 7 : 6;
    if (button == (right ? SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2 : SDL_GAMEPAD_BUTTON_LEFT_PADDLE2)) return right ? 9 : 8;
    return -1;
}
u64 gamepad_button(u32 id, int button) {
    SDL_Gamepad* g = SDL_GetGamepadFromID(id);
    int control = snx_pad_of_button(button);
    int type, bit, slot;
    SnxPadMap map;
    if (!g) return 0;
    type = SDL_GetGamepadType(g);
    if (type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT) {
        bit = joycon_button_bit(button, type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT);
        return bit < 0 ? 0 : 1ull << bit;
    }
    if (control < 0) return 0;
    for (slot = 0; slot < SNX_GAMEPADS && g_pads[slot] != g; slot++) {}
    if (slot < SNX_GAMEPADS && (g_menu_layout.blocked[slot] & (1u << control))) return 0;
    map_of(slot < SNX_GAMEPADS ? slot : -1, &map);
    return map.bit[control] < 0 ? 0 : 1ull << map.bit[control];
}
int gamepad_slot_type(int slot) {
    if (slot < 0 || slot >= SNX_GAMEPADS || !g_pads[slot]) return SDL_GAMEPAD_TYPE_UNKNOWN;
    return SDL_GetGamepadType(g_pads[slot]);
}
int gamepad_slot_connected(int slot) { return slot >= 0 && slot < SNX_GAMEPADS && g_pads[slot] != NULL; }
u32 gamepad_slot_id(int slot) { return gamepad_slot_connected(slot) ? SDL_GetGamepadID(g_pads[slot]) : 0; }
static u64 joycon_buttons(SDL_Gamepad* g, int right) {
    u64 bits = 0;
    int button, bit;
    for (button = 0; button < SDL_GAMEPAD_BUTTON_COUNT; button++) {
        bit = joycon_button_bit(button, right);
        if (bit >= 0 && SDL_GetGamepadButton(g, (SDL_GamepadButton)button)) bits |= 1ull << bit;
    }
    return bits;
}
void gamepad_state_slot(int slot, u64* buttons, i32 sticks[4]) {
    SDL_Gamepad* g;
    SnxPadMap map;
    int c, type;
    *buttons = 0;
    sticks[0] = sticks[1] = sticks[2] = sticks[3] = 0;
    if (slot < 0 || slot >= SNX_GAMEPADS || !(g = g_pads[slot])) return;
    type = SDL_GetGamepadType(g);
    if (type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT) {
        int right = type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT;
        *buttons = joycon_buttons(g, right);
        sticks[right ? 2 : 0] = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX);
        sticks[right ? 3 : 1] = up(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY));
        dz(&sticks[right ? 2 : 0], &sticks[right ? 3 : 1]);
        return;
    }
    map_of(slot, &map);
    for (c = 0; c < SNX_PAD_CONTROLS; c++) {
        int held = snx_pad_held(g, c);
        if (!held) g_menu_layout.blocked[slot] &= ~(1u << c);
        if (held && !(g_menu_layout.blocked[slot] & (1u << c)) && map.bit[c] >= 0)
            *buttons |= 1ull << map.bit[c];
    }
    sticks[0] = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX);
    sticks[1] = up(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY));
    dz(&sticks[0], &sticks[1]);
    sticks[2] = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTX);
    sticks[3] = up(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTY));
    dz(&sticks[2], &sticks[3]);
}
/* Every sensor reading between two of the game's samples, summed: a pad's IMU reports at 200 to 1000 Hz and the
   game samples at 60. Taking the latest reading alone (SDL_GetGamepadSensorData) held one instant for a whole frame:
   a button press's knock, or the rumble it starts, is a vibration of a few milliseconds whose one sample, held,
   read as a fast turn and a tilt that weren't there, the aim jumping and gravity's correction pulling it back over
   the next second. The console's own sampling gives the game every reading; the mean over the frame is the turn the
   frame actually saw (Eden runs its MotionInput on every SDL sensor event for the same reason) */
void gamepad_sensor_event(u32 id, int type, const float data[3]) {
    SensorSum* to;
    int slot, i;
    for (slot = 0; slot < SNX_GAMEPADS; slot++) { /* the player whose motion this pad gives */
        SDL_Gamepad* from = behind(slot);
        if (!from) from = g_pads[slot];
        if (from && SDL_GetGamepadID(from) == id) break;
    }
    if (slot == SNX_GAMEPADS) return;
    switch (type) {
    case SDL_SENSOR_ACCEL: to = &g_accel_sum[slot][SUM_MAIN]; break;
    case SDL_SENSOR_GYRO: to = &g_gyro_sum[slot][SUM_MAIN]; break;
    case SDL_SENSOR_ACCEL_L: to = &g_accel_sum[slot][SUM_LEFT]; break;
    case SDL_SENSOR_GYRO_L: to = &g_gyro_sum[slot][SUM_LEFT]; break;
    case SDL_SENSOR_ACCEL_R: to = &g_accel_sum[slot][SUM_RIGHT]; break;
    case SDL_SENSOR_GYRO_R: to = &g_gyro_sum[slot][SUM_RIGHT]; break;
    default: return;
    }
    for (i = 0; i < 3; i++) to->sum[i] += data[i];
    to->n++;
}
/* the frame's mean reading, and the sum started over; the latest one when none came in this frame */
static int frame_reading(SDL_Gamepad* g, SDL_SensorType type, SensorSum* sum, float out[3]) {
    int i, ok = 1;
    if (sum->n > 0)
        for (i = 0; i < 3; i++) out[i] = sum->sum[i] / (float)sum->n;
    else
        ok = SDL_GetGamepadSensorData(g, type, out, 3);
    memset(sum, 0, sizeof *sum);
    return ok;
}
static int sample_sensor(SDL_Gamepad* g, int slot, int which, SDL_SensorType accel_type, SDL_SensorType gyro_type,
                         PadMotion* out) {
    float a[3], w[3];
    int have_a, have_w;
    if (!SDL_GamepadSensorEnabled(g, accel_type) || !SDL_GamepadSensorEnabled(g, gyro_type)) return 0;
    have_a = frame_reading(g, accel_type, &g_accel_sum[slot][which], a);
    have_w = frame_reading(g, gyro_type, &g_gyro_sum[slot][which], w);
    if (!have_a || !have_w) return 0;
    /* SDL acceleration is m/s^2. Horizon uses g, with Y up and Z toward the player. */
    out->acceleration[0] = -a[0] / 9.80665f;
    out->acceleration[1] = a[2] / 9.80665f;
    out->acceleration[2] = -a[1] / 9.80665f;
    /* SDL's gyroscope reads radians a second, the console's revolutions a second (Eden's SDL driver divides by 2 pi
       the same way): taken as they were, turns were 6.3 times what they are */
    const float turn = 6.28318530718f;
    out->angular_velocity[0] = w[0] / turn;
    out->angular_velocity[1] = -w[2] / turn;
    out->angular_velocity[2] = w[1] / turn;
    out->valid = 1;
    return 1;
}
void gamepad_motion(int slot, PadMotion out[2]) {
    SDL_Gamepad* g;
    int left, right;
    memset(out, 0, 2 * sizeof *out);
    if (slot < 0 || slot >= SNX_GAMEPADS || !(g = g_pads[slot])) return;
    if (behind(slot)) g = behind(slot); /* Steam's pad: the motion of the controller behind it */
    left = sample_sensor(g, slot, SUM_LEFT, SDL_SENSOR_ACCEL_L, SDL_SENSOR_GYRO_L, &out[0]);
    right = sample_sensor(g, slot, SUM_RIGHT, SDL_SENSOR_ACCEL_R, SDL_SENSOR_GYRO_R, &out[1]);
    if (!left && !right) sample_sensor(g, slot, SUM_MAIN, SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO, &out[0]);
}

void gamepad_state(u64* buttons, i32 sticks[4]) {
    u64 b = 0;
    int i;
    sticks[0] = sticks[1] = sticks[2] = sticks[3] = 0;
    for (i = 0; i < SNX_GAMEPADS; i++) {
        SDL_Gamepad* g = g_pads[i];
        u64 one;
        i32 axes[4];
        unsigned held = 0;
        int c;
        if (g)
            for (c = 0; c < SNX_PAD_CONTROLS; c++)
                if (snx_pad_held(g, c)) held |= 1u << c;
        __atomic_store_n(&g_held[i], held, __ATOMIC_RELAXED); /* the renderer's thread draws them */
        if (!g) continue;
        gamepad_state_slot(i, &one, axes);
        b |= one;
        if (!sticks[0] && !sticks[1]) {
            sticks[0] = axes[0];
            sticks[1] = axes[1];
        }
        if (!sticks[2] && !sticks[3]) {
            sticks[2] = axes[2];
            sticks[3] = axes[3];
        }
    }
    *buttons = b;
}

/* A pad with HD rumble (Switch controllers, a DualSense, Valve's): it plays an amplitude as the console's does */
static int hd_rumble(SDL_Gamepad* g) {
    SDL_GamepadType t = SDL_GetGamepadType(g);
    return t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT ||
           t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR ||
           t == SDL_GAMEPAD_TYPE_PS5 || SDL_GetGamepadVendor(g) == 0x28DE;
}
/* One band of the game's vibration (an amplitude and its softening, 0 to 65535 each, hid.h's PadState.rumble) as a
   motor's strength, as Eden plays it (emulated_controller.cpp's SetVibration, sdl_driver.cpp, GPL-3.0-or-later): the
   player's strength first; then a curve that lifts small amplitudes, which an ordinary pad's motors didn't feel, while
   1.0 stays 1.0 (flatter under 70% strength, none for HD rumble); then softened for the band's frequency. Played as
   they came, a game's light touches were nothing and its strong ones all the motor had */
static Uint16 rumble_motor(u32 amplitude, u32 softening, u32 percent, int hd) {
    float a = (float)amplitude / 65535.0f * (float)percent / 100.0f, factor = hd ? 1.0f : percent > 70 ? 0.35f : 0.5f;
    float v;
    if (a > 1.0f) a = 1.0f;
    if (!(a > 0.0f)) return 0;
    v = (a + powf(a, factor)) * 0.5f * 65535.0f * (1.0f - (float)softening / 65535.0f);
    return v >= 65535.0f ? 65535 : (Uint16)v;
}
/* each motor as the stronger of the two devices' bands: the heavy one low, the light one high. SDL sends a pad only
   what changed, and stops it when the time runs out: the game's thread may stop sending */
static void rumble_play(int slot, u64 left, u64 right) {
    u32 percent = strength(slot);
    int hd = hd_rumble(g_pads[slot]);
    Uint16 ll = rumble_motor((u32)(left & 0xFFFF), (u32)(left >> 32 & 0xFFFF), percent, hd);
    Uint16 rl = rumble_motor((u32)(right & 0xFFFF), (u32)(right >> 32 & 0xFFFF), percent, hd);
    Uint16 lh = rumble_motor((u32)(left >> 16 & 0xFFFF), (u32)(left >> 48), percent, hd);
    Uint16 rh = rumble_motor((u32)(right >> 16 & 0xFFFF), (u32)(right >> 48), percent, hd);
    SDL_RumbleGamepad(g_pads[slot], ll > rl ? ll : rl, lh > rh ? lh : rh, 100);
}
void gamepad_rumble(u64 left, u64 right) {
    for (int i = 0; i < SNX_GAMEPADS; i++)
        if (g_pads[i]) rumble_play(i, left, right);
}
void gamepad_rumble_slot(int slot, u64 left, u64 right) {
    if (slot < 0 || slot >= SNX_GAMEPADS || !g_pads[slot]) return;
    rumble_play(slot, left, right);
}
/* the light of every open gamepad that has one (the DualSense's and DualShock 4's light bar); the others ignore it */
void gamepad_led(u8 r, u8 g, u8 b) {
    for (int i = 0; i < SNX_GAMEPADS; i++)
        if (g_pads[i]) SDL_SetGamepadLED(g_pads[i], r, g, b);
}
