/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Steam Input (runtime/platform/backend/gamepad.c) on SDL's virtual pads: Steam lists the controller it reads in
   SDL_GAMECONTROLLER_IGNORE_DEVICES and gives the game its virtual gamepad, which has no sensors. The player plays on
   Steam's pad, and its motion is the motion of the listed controller, whose own presses reach nothing */
#include "nx/runtime/platform/gamepad.h"
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/plat.h"
#include "nx/runtime/platform/overlay.h"
#include "nx/runtime/pause.h"
#include "common/utilities/common.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
char g_confdir[1024], g_exedir[1024];
char* backend_launcher_folder(void) { return snx_strdup(g_exedir[0] ? g_exedir : "."); }
void logf_(int lvl, const char* fmt, ...) {
    (void)lvl;
    (void)fmt;
}
void pm_lock(PMutex* m) { (void)m; }
void pm_unlock(PMutex* m) { (void)m; }
void ini_set(const char* k, const char* v) {
    (void)k;
    (void)v;
}
void overlay_toast(const char* text, u64 now_ns) {
    (void)text;
    (void)now_ns;
}
int game_pause(void) { return 0; }
void game_resume(void) {}
int game_paused(void) { return 0; }
#define CHECK(e)                                                                                                       \
    do {                                                                                                               \
        if (!(e)) {                                                                                                    \
            fprintf(stderr, "gamepad_steam.c:%d: check failed: %s\n", __LINE__, #e);                                   \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)
#define STEAM_PAD  0x28de, 0x11ff
#define CONTROLLER 0x28de, 0x1304

static void pump(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_GAMEPAD_ADDED)
            gamepad_open(e.gdevice.which);
        else if (e.type == SDL_EVENT_GAMEPAD_REMOVED)
            gamepad_close(e.gdevice.which);
        else if (e.type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE)
            gamepad_sensor_event(e.gsensor.which, e.gsensor.sensor, e.gsensor.data);
    }
}
static bool SDLCALL sensors_enabled(void* pad, bool enabled) {
    (void)pad;
    (void)enabled;
    return true;
}
static SDL_Joystick* attach(Uint16 vendor, Uint16 product, int sensors) {
    static const SDL_VirtualJoystickSensorDesc motion[2] = {{SDL_SENSOR_ACCEL, 60.0f}, {SDL_SENSOR_GYRO, 60.0f}};
    SDL_VirtualJoystickDesc d;
    SDL_Joystick* j;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    d.naxes = SDL_GAMEPAD_AXIS_COUNT;
    d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    d.vendor_id = vendor;
    d.product_id = product;
    if (sensors) {
        d.nsensors = 2;
        d.sensors = motion;
        d.SetSensorsEnabled = sensors_enabled;
    }
    j = SDL_OpenJoystick(SDL_AttachVirtualJoystick(&d));
    CHECK(j != NULL);
    pump();
    return j;
}

int main(void) {
    SDL_Joystick *steam, *controller;
    PadMotion sample[2];
    u64 b;
    i32 s[4];
    /* as Steam starts a game: its pad allowed, the controller it reads listed */
    SDL_setenv_unsafe("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD", "1", 1);
    SDL_setenv_unsafe("SDL_GAMECONTROLLER_IGNORE_DEVICES", "0x28DE/0x1304,0x28DE/0x1102", 1);
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0x28de/0x11ff,0x28de/0x1304"); /* no real pad */
    gamepad_steam_reveal();
    CHECK(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD));
    gamepad_scan();

    controller = attach(CONTROLLER, 1); /* SDL can find it before Steam's pad: it takes no player */
    CHECK(!gamepad_slot_connected(0));
    CHECK(gamepad_motion_only(SDL_GetJoystickID(controller)));
    steam = attach(STEAM_PAD, 0);
    CHECK(gamepad_slot_connected(0) && !gamepad_slot_connected(1));
    CHECK(gamepad_slot_id(0) == SDL_GetJoystickID(steam));
    CHECK(!gamepad_motion_only(SDL_GetJoystickID(steam)));

    /* the controller's press is Steam's pad's too: only the pad's counts */
    SDL_SetJoystickVirtualButton(controller, SDL_GAMEPAD_BUTTON_SOUTH, true);
    pump();
    gamepad_state(&b, s);
    CHECK(b == 0);
    SDL_SetJoystickVirtualButton(controller, SDL_GAMEPAD_BUTTON_SOUTH, false);
    SDL_SetJoystickVirtualButton(steam, SDL_GAMEPAD_BUTTON_SOUTH, true);
    pump();
    gamepad_state(&b, s);
    CHECK(b != 0);
    SDL_SetJoystickVirtualButton(steam, SDL_GAMEPAD_BUTTON_SOUTH, false);
    pump();

    /* the player on Steam's pad turns with the controller */
    {
        const float accel[3] = {0.0f, 9.80665f, 0.0f}, gyro[3] = {1.0f, 2.0f, 3.0f};
        const float turn = 6.28318530718f;
        Uint64 now = SDL_GetTicksNS();
        CHECK(SDL_SendJoystickVirtualSensorData(controller, SDL_SENSOR_ACCEL, now, accel, 3));
        CHECK(SDL_SendJoystickVirtualSensorData(controller, SDL_SENSOR_GYRO, now, gyro, 3));
        SDL_UpdateGamepads();
        pump();
        gamepad_motion(0, sample);
        CHECK(sample[0].valid);
        CHECK(fabsf(sample[0].angular_velocity[0] - 1.0f / turn) < 0.0001f &&
              fabsf(sample[0].angular_velocity[1] + 3.0f / turn) < 0.0001f &&
              fabsf(sample[0].angular_velocity[2] - 2.0f / turn) < 0.0001f);
        CHECK(fabsf(sample[0].acceleration[2] + 1.0f) < 0.001f);
    }

    /* the controller leaves: the player stays, with no motion */
    SDL_DetachVirtualJoystick(SDL_GetJoystickID(controller));
    SDL_CloseJoystick(controller);
    pump();
    CHECK(gamepad_slot_connected(0));
    gamepad_motion(0, sample);
    CHECK(!sample[0].valid);
    SDL_CloseJoystick(steam);
    SDL_Quit();
    printf("gamepad_steam: ok\n");
    return 0;
}
