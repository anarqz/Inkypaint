// SPDX-License-Identifier: GPL-3.0-or-later
#include "sdl3_gamepad.h"
#include "kbm_input.h"
#include "stick_calibration.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace pc_aot {
namespace {

constexpr uint32_t kSdlInitGamepad = 0x00002000u;
constexpr uint32_t kSdlInitSensor  = 0x00008000u;
constexpr int kSdlSensorAccel = 1;
constexpr int kSdlSensorGyro  = 2;

// SDL3 SDL_GamepadButton enum values
constexpr int kBtnSouth         = 0;
constexpr int kBtnEast          = 1;
constexpr int kBtnWest          = 2;
constexpr int kBtnNorth         = 3;
constexpr int kBtnBack          = 4;
constexpr int kBtnGuide         = 5;
constexpr int kBtnStart         = 6;
constexpr int kBtnLeftStick     = 7;
constexpr int kBtnRightStick    = 8;
constexpr int kBtnLeftShoulder  = 9;
constexpr int kBtnRightShoulder = 10;
constexpr int kBtnDpadUp        = 11;
constexpr int kBtnDpadDown      = 12;
constexpr int kBtnDpadLeft      = 13;
constexpr int kBtnDpadRight     = 14;

// SDL3 SDL_GamepadAxis enum values
constexpr int kAxisLeftX        = 0;
constexpr int kAxisLeftY        = 1;
constexpr int kAxisRightX       = 2;
constexpr int kAxisRightY       = 3;
constexpr int kAxisLeftTrigger  = 4;
constexpr int kAxisRightTrigger = 5;

// SDL3 SDL_GamepadType enum values
constexpr int kTypeXbox360        = 2;
constexpr int kTypeXboxOne        = 3;
constexpr int kTypePs3            = 4;
constexpr int kTypePs4            = 5;
constexpr int kTypePs5            = 6;
constexpr int kTypeSwitchPro      = 7;
constexpr int kTypeSwitchJoyLeft  = 8;
constexpr int kTypeSwitchJoyRight = 9;
constexpr int kTypeSwitchJoyPair  = 10;

constexpr uint16_t kVidValve     = 0x28de;
constexpr uint16_t kVidSony      = 0x054c;
constexpr uint16_t kVidMicrosoft = 0x045e;
constexpr uint16_t kVidNintendo  = 0x057e;

constexpr VibrationValue kIdleVibration{0.0f, 160.0f, 0.0f, 320.0f};

float sanitize_amp(float v) {
    if (!std::isfinite(v) || v <= 0.0f) return 0.0f;
    return std::min(v, 1.0f);
}

float sanitize_freq(float v, float fallback) {
    if (!std::isfinite(v) || v <= 0.0f) return fallback;
    return std::clamp(v, 40.0f, 1250.0f);
}

VibrationValue sanitize_vibration(const VibrationValue &in) {
    return VibrationValue{
        sanitize_amp(in.amplitude_low),
        sanitize_freq(in.frequency_low, 160.0f),
        sanitize_amp(in.amplitude_high),
        sanitize_freq(in.frequency_high, 320.0f),
    };
}

#if defined(_WIN32)
struct XInputVibration {
    uint16_t left_motor_speed;
    uint16_t right_motor_speed;
};
using XInputSetStateFn = uint32_t(__stdcall *)(uint32_t, XInputVibration *);

void xinput_fallback_rumble(DualMotorRumble r) {
    static std::once_flag once;
    static XInputSetStateFn fn = nullptr;
    std::call_once(once, [] {
        for (const char *dll : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"}) {
            if (HMODULE mod = LoadLibraryA(dll)) {
                fn = reinterpret_cast<XInputSetStateFn>(GetProcAddress(mod, "XInputSetState"));
                if (fn) break;
            }
        }
    });
    if (!fn) return;
    XInputVibration vib{r.low, r.high};
    fn(0, &vib);
}
#endif

struct PadSnapshot {
    bool connected = false;
    bool south = false, east = false, west = false, north = false;
    bool l3 = false, r3 = false, l = false, r = false;
    bool plus = false, minus = false;
    bool guide = false; // Home / Guide / PS: no Npad bit, read by the in-game overlay only
    bool dpad_l = false, dpad_u = false, dpad_r = false, dpad_d = false;
    float lx = 0.0f, ly = 0.0f, rx = 0.0f, ry = 0.0f;
    float lt = 0.0f, rt = 0.0f;
    int icon_style = ICON_SWITCH;
};

struct Sdl3Api {
    void *lib = nullptr;
    bool (*SetHint)(const char *, const char *) = nullptr;
    bool (*InitSubSystem)(uint32_t) = nullptr;
    void (*UpdateGamepads)() = nullptr;
    uint32_t *(*GetGamepads)(int *) = nullptr;
    void *(*OpenGamepad)(uint32_t) = nullptr;
    void (*CloseGamepad)(void *) = nullptr;
    bool (*GamepadConnected)(void *) = nullptr;
    const char *(*GetGamepadName)(void *) = nullptr;
    uint16_t (*GetGamepadVendor)(void *) = nullptr;
    uint16_t (*GetGamepadProduct)(void *) = nullptr;
    int (*GetGamepadType)(void *) = nullptr;
    bool (*GetGamepadButton)(void *, int) = nullptr;
    int16_t (*GetGamepadAxis)(void *, int) = nullptr;
    bool (*GamepadHasSensor)(void *, int) = nullptr;
    bool (*SetGamepadSensorEnabled)(void *, int, bool) = nullptr;
    bool (*GetGamepadSensorData)(void *, int, float *, int) = nullptr;
    bool (*RumbleGamepad)(void *, uint16_t, uint16_t, uint32_t) = nullptr;
    bool (*SetGamepadLED)(void *, uint8_t, uint8_t, uint8_t) = nullptr; // optional
    // Controller identity for stick calibration (optional: an SDL3 too old to have them
    // simply leaves the pads uncalibrated). SDL_GUID is a 16-byte value type, declared
    // exactly as SDL declares it so the platform's own by-value ABI applies.
    struct Guid {
        uint8_t data[16];
    };
    Guid (*GetGamepadGUIDForID)(uint32_t) = nullptr;
    void (*GUIDToString)(Guid, char *, int) = nullptr;
    const char *(*GetGamepadSerial)(void *) = nullptr;
    void (*Free)(void *) = nullptr;

    bool load() {
#if defined(_WIN32)
        auto try_load = [](const std::string &p) -> HMODULE {
            return LoadLibraryA(p.c_str());
        };
        HMODULE mod = nullptr;
        char exe_buf[MAX_PATH]{};
        if (GetModuleFileNameA(nullptr, exe_buf, MAX_PATH) > 0) {
            std::filesystem::path dir = std::filesystem::path(exe_buf).parent_path();
            for (const auto &cand : {dir / "SDL3.dll", dir.parent_path() / "SDL3.dll"}) {
                if (std::filesystem::is_regular_file(cand)) {
                    mod = try_load(cand.string());
                    if (mod) break;
                }
            }
        }
        if (!mod) mod = LoadLibraryA("SDL3.dll");
        if (!mod) return false;
        lib = static_cast<void *>(mod);
        auto sym = [mod](const char *name) -> void * {
            return reinterpret_cast<void *>(GetProcAddress(mod, name));
        };
#elif defined(__linux__)
        void *mod = nullptr;
        if (const char *appdir = std::getenv("APPDIR"); appdir && *appdir) {
            for (const auto &cand : {
                     std::filesystem::path(appdir) / "usr/lib/libSDL3.so.0",
                     std::filesystem::path(appdir) / "usr/bin/libSDL3.so.0"}) {
                if (std::filesystem::exists(cand)) {
                    mod = dlopen(cand.c_str(), RTLD_LAZY | RTLD_LOCAL);
                    if (mod) break;
                }
            }
        }
        if (!mod) {
            char exe_buf[4096]{};
            const ssize_t n = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
            if (n > 0) {
                std::filesystem::path dir = std::filesystem::path(std::string(exe_buf, size_t(n))).parent_path();
                const auto cand = dir / "libSDL3.so.0";
                if (std::filesystem::exists(cand)) {
                    mod = dlopen(cand.c_str(), RTLD_LAZY | RTLD_LOCAL);
                }
            }
        }
        if (!mod) mod = dlopen("libSDL3.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!mod) mod = dlopen("libSDL3.so", RTLD_LAZY | RTLD_LOCAL);
        if (!mod) return false;
        lib = mod;
        auto sym = [mod](const char *name) -> void * {
            return dlsym(mod, name);
        };
#else
        return false;
#endif
        SetHint                 = reinterpret_cast<decltype(SetHint)>(sym("SDL_SetHint"));
        InitSubSystem           = reinterpret_cast<decltype(InitSubSystem)>(sym("SDL_InitSubSystem"));
        UpdateGamepads          = reinterpret_cast<decltype(UpdateGamepads)>(sym("SDL_UpdateGamepads"));
        GetGamepads             = reinterpret_cast<decltype(GetGamepads)>(sym("SDL_GetGamepads"));
        OpenGamepad             = reinterpret_cast<decltype(OpenGamepad)>(sym("SDL_OpenGamepad"));
        CloseGamepad            = reinterpret_cast<decltype(CloseGamepad)>(sym("SDL_CloseGamepad"));
        GamepadConnected        = reinterpret_cast<decltype(GamepadConnected)>(sym("SDL_GamepadConnected"));
        GetGamepadName          = reinterpret_cast<decltype(GetGamepadName)>(sym("SDL_GetGamepadName"));
        GetGamepadVendor        = reinterpret_cast<decltype(GetGamepadVendor)>(sym("SDL_GetGamepadVendor"));
        GetGamepadProduct       = reinterpret_cast<decltype(GetGamepadProduct)>(sym("SDL_GetGamepadProduct"));
        GetGamepadType          = reinterpret_cast<decltype(GetGamepadType)>(sym("SDL_GetGamepadType"));
        GetGamepadButton        = reinterpret_cast<decltype(GetGamepadButton)>(sym("SDL_GetGamepadButton"));
        GetGamepadAxis          = reinterpret_cast<decltype(GetGamepadAxis)>(sym("SDL_GetGamepadAxis"));
        GamepadHasSensor        = reinterpret_cast<decltype(GamepadHasSensor)>(sym("SDL_GamepadHasSensor"));
        SetGamepadSensorEnabled = reinterpret_cast<decltype(SetGamepadSensorEnabled)>(sym("SDL_SetGamepadSensorEnabled"));
        GetGamepadSensorData    = reinterpret_cast<decltype(GetGamepadSensorData)>(sym("SDL_GetGamepadSensorData"));
        RumbleGamepad           = reinterpret_cast<decltype(RumbleGamepad)>(sym("SDL_RumbleGamepad"));
        SetGamepadLED           = reinterpret_cast<decltype(SetGamepadLED)>(sym("SDL_SetGamepadLED"));
        GetGamepadGUIDForID     = reinterpret_cast<decltype(GetGamepadGUIDForID)>(sym("SDL_GetGamepadGUIDForID"));
        GUIDToString            = reinterpret_cast<decltype(GUIDToString)>(sym("SDL_GUIDToString"));
        GetGamepadSerial        = reinterpret_cast<decltype(GetGamepadSerial)>(sym("SDL_GetGamepadSerial"));
        Free                    = reinterpret_cast<decltype(Free)>(sym("SDL_free"));

        if (!InitSubSystem || !UpdateGamepads || !GetGamepads || !OpenGamepad ||
            !GetGamepadButton || !GetGamepadAxis) {
            unload();
            return false;
        }
        return true;
    }

    void unload() {
        if (!lib) return;
#if defined(_WIN32)
        FreeLibrary(static_cast<HMODULE>(lib));
#elif defined(__linux__)
        dlclose(lib);
#endif
        lib = nullptr;
    }
};

} // namespace

DualMotorRumble map_hd_rumble_to_dual_motor(
    const VibrationValue &left, const VibrationValue &right, float gain) {
    if (!std::isfinite(gain) || gain <= 0.0f) return {0, 0};
    const float l_lo = sanitize_amp(left.amplitude_low);
    const float r_lo = sanitize_amp(right.amplitude_low);
    const float l_hi = sanitize_amp(left.amplitude_high);
    const float r_hi = sanitize_amp(right.amplitude_high);

    const float lo_comb = (std::max(l_lo, r_lo) + 0.35f * std::min(l_lo, r_lo)) * gain;
    const float hi_comb = (std::max(l_hi, r_hi) + 0.35f * std::min(l_hi, r_hi)) * gain;

    const float lo = lo_comb < 0.005f ? 0.0f : std::min(lo_comb, 1.0f);
    const float hi = hi_comb < 0.005f ? 0.0f : std::min(hi_comb, 1.0f);
    return DualMotorRumble{
        static_cast<uint16_t>(std::lround(lo * 65535.0f)),
        static_cast<uint16_t>(std::lround(hi * 65535.0f)),
    };
}

int detect_sdl3_gamepad_icon_style(uint16_t vendor_id, int sdl_gamepad_type, const char *name) {
    if (vendor_id == kVidSony) return ICON_PS5;
    if (vendor_id == kVidMicrosoft) return ICON_XBOX;
    if (vendor_id == kVidValve) return ICON_XBOX; // Steam Controller & Steam Deck use Xbox ABXY layout
    if (vendor_id == kVidNintendo) return ICON_SWITCH;

    switch (sdl_gamepad_type) {
    case kTypePs3:
    case kTypePs4:
    case kTypePs5:
        return ICON_PS5;
    case kTypeXbox360:
    case kTypeXboxOne:
        return ICON_XBOX;
    case kTypeSwitchPro:
    case kTypeSwitchJoyLeft:
    case kTypeSwitchJoyRight:
    case kTypeSwitchJoyPair:
        return ICON_SWITCH;
    default:
        break;
    }
    return KbmInput::detect_gamepad_icon_style(name, nullptr);
}

struct Sdl3GamepadManager::Impl {
    mutable std::mutex pad_mu;
    PadSnapshot snapshot{};
    // The open pad's calibration identity (stickcal::make_controller_id's output) and
    // display name, guarded by pad_mu and set when the pad opens.
    std::string pad_id;
    std::string pad_name;

    mutable std::mutex imu_mu;
    ImuCallback imu_cb;

    mutable std::mutex rumble_mu;
    VibrationValue motor[2]{kIdleVibration, kIdleVibration};
    DualMotorRumble target_rumble{0, 0};
    bool rumble_dirty = false;
    bool rumble_enabled = true;
    float rumble_gain = 1.0f;
    bool rumble_log = false;

    std::atomic_bool started{false};
    std::atomic_bool available{false};
    std::atomic_bool connected{false};
    std::atomic_bool has_imu{false};
    std::atomic_bool env_loaded{false};

    // The light bar colour the game asks for (0xRRGGBB), or kNoLed.
    static constexpr uint32_t kNoLed = 0xffffffffu;
    std::atomic<uint32_t> led_rgb{kNoLed};

    void load_env_once() {
        if (env_loaded.exchange(true)) return;
        std::lock_guard lock(rumble_mu);
        if (const char *e = std::getenv("DM_RUMBLE"); e && *e)
            rumble_enabled = (std::atoi(e) != 0);
        if (const char *e = std::getenv("DM_RUMBLE_GAIN"); e && *e) {
            const float g = static_cast<float>(std::atof(e));
            if (std::isfinite(g) && g >= 0.0f) rumble_gain = std::min(g, 2.0f);
        }
        if (const char *e = std::getenv("DM_RUMBLE_LOG"); e && std::atoi(e) != 0)
            rumble_log = true;
    }

    void update_rumble_locked() {
        const DualMotorRumble next = rumble_enabled
            ? map_hd_rumble_to_dual_motor(motor[0], motor[1], rumble_gain)
            : DualMotorRumble{0, 0};
        if (next.low != target_rumble.low || next.high != target_rumble.high) {
            target_rumble = next;
            rumble_dirty = true;
            if (rumble_log) {
                std::fprintf(stderr, "[hid] rumble: L(lo=%.2f hi=%.2f) R(lo=%.2f hi=%.2f) -> motor(lo=%u hi=%u)\n",
                             motor[0].amplitude_low, motor[0].amplitude_high,
                             motor[1].amplitude_low, motor[1].amplitude_high,
                             unsigned(next.low), unsigned(next.high));
            }
#if defined(_WIN32)
            if (!available.load(std::memory_order_relaxed)) {
                xinput_fallback_rumble(next);
            }
#endif
        }
    }

    void thread_main() {
        if (const char *dis = std::getenv("DM_SDL3_DISABLE"); dis && std::atoi(dis) != 0) {
            return;
        }
        Sdl3Api sdl{};
        if (!sdl.load()) return;

        // Enable Steam Controller / Steam Deck / Hori Steam HIDAPI drivers BEFORE SDL_InitSubSystem
        // so Steam Controllers work natively over USB, wireless dongle, and BLE (buttons, trackpads,
        // sticks, triggers, gyro/accel IMU, and haptic rumble emulation).
        if (sdl.SetHint) {
            sdl.SetHint("SDL_JOYSTICK_HIDAPI", "1");
            sdl.SetHint("SDL_JOYSTICK_HIDAPI_STEAM", "1");
            sdl.SetHint("SDL_JOYSTICK_HIDAPI_STEAMDECK", "1");
            sdl.SetHint("SDL_JOYSTICK_HIDAPI_STEAM_HORI", "1");
            sdl.SetHint("SDL_JOYSTICK_HIDAPI_STEAM_HOME_LED", "1");
            sdl.SetHint("SDL_JOYSTICK_HIDAPI_STEAM_PAIRING", "1");
            sdl.SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
            sdl.SetHint("SDL_GAMECONTROLLER_USE_BUTTON_LABELS", "0");
        }

        if (!sdl.InitSubSystem(kSdlInitGamepad | kSdlInitSensor)) {
            if (!sdl.InitSubSystem(kSdlInitGamepad)) {
                sdl.unload();
                return;
            }
        }
        available.store(true, std::memory_order_relaxed);
        std::fprintf(stderr, "PC HID SDL3 gamepad backend initialized (Steam Controller HIDAPI + rumble enabled)\n");

        void *pad = nullptr;
        bool pad_accel = false;
        bool pad_gyro = false;
        int pad_icon_style = ICON_SWITCH;
        auto last_rumble_sent = std::chrono::steady_clock::now() - std::chrono::seconds(1);
        uint32_t led_sent = kNoLed;
        auto last_led_sent = last_rumble_sent;
        DualMotorRumble last_sent{0, 0};

        for (;;) {
            sdl.UpdateGamepads();

            // Handle controller disconnect cleanly.
            if (pad && sdl.GamepadConnected && !sdl.GamepadConnected(pad)) {
                if (sdl.RumbleGamepad) sdl.RumbleGamepad(pad, 0, 0, 0);
                if (sdl.CloseGamepad) sdl.CloseGamepad(pad);
                pad = nullptr;
                pad_accel = pad_gyro = false;
                connected.store(false, std::memory_order_relaxed);
                has_imu.store(false, std::memory_order_relaxed);
                {
                    std::lock_guard lock(pad_mu);
                    snapshot = PadSnapshot{};
                    pad_id.clear();
                    pad_name.clear();
                }
                std::fprintf(stderr, "PC HID SDL3 gamepad disconnected\n");
            }

            // Hot-plug scan when no gamepad is currently open.
            if (!pad) {
                int count = 0;
                uint32_t *ids = sdl.GetGamepads(&count);
                if (ids && count > 0) {
                    pad = sdl.OpenGamepad(ids[0]);
                    if (pad) {
                        const uint16_t vid = sdl.GetGamepadVendor ? sdl.GetGamepadVendor(pad) : 0;
                        const uint16_t pid = sdl.GetGamepadProduct ? sdl.GetGamepadProduct(pad) : 0;
                        const int gtype = sdl.GetGamepadType ? sdl.GetGamepadType(pad) : 0;
                        const char *nm = sdl.GetGamepadName ? sdl.GetGamepadName(pad) : "Gamepad";
                        pad_icon_style = detect_sdl3_gamepad_icon_style(vid, gtype, nm);

                        // The identity the calibration file is keyed by: SDL's GUID for
                        // this instance (plus the pad's serial when it reports one), the
                        // same string the launcher derives for the same pad. Without the
                        // GUID symbols the id falls back to vendor/product/name, and an
                        // SDL3 that old simply matches no saved profile.
                        char guid_str[40]{};
                        if (sdl.GetGamepadGUIDForID && sdl.GUIDToString) {
                            const auto guid = sdl.GetGamepadGUIDForID(ids[0]);
                            sdl.GUIDToString(guid, guid_str, sizeof(guid_str));
                        }
                        const std::string cal_id = stickcal::make_controller_id(
                            guid_str[0] ? guid_str : nullptr,
                            sdl.GetGamepadSerial ? sdl.GetGamepadSerial(pad) : nullptr,
                            vid, pid, nm);
                        {
                            std::lock_guard lock(pad_mu);
                            pad_id = cal_id;
                            pad_name = nm ? nm : "";
                        }

                        pad_accel = sdl.GamepadHasSensor && sdl.SetGamepadSensorEnabled &&
                                    sdl.GetGamepadSensorData && sdl.GamepadHasSensor(pad, kSdlSensorAccel);
                        pad_gyro = sdl.GamepadHasSensor && sdl.SetGamepadSensorEnabled &&
                                   sdl.GetGamepadSensorData && sdl.GamepadHasSensor(pad, kSdlSensorGyro);
                        if (pad_accel) sdl.SetGamepadSensorEnabled(pad, kSdlSensorAccel, true);
                        if (pad_gyro) sdl.SetGamepadSensorEnabled(pad, kSdlSensorGyro, true);

                        connected.store(true, std::memory_order_relaxed);
                        has_imu.store(pad_accel || pad_gyro, std::memory_order_relaxed);
                        led_sent = kNoLed; // a new pad takes the current colour at once
                        {
                            std::lock_guard lock(rumble_mu);
                            rumble_dirty = (target_rumble.low != 0 || target_rumble.high != 0);
                        }
                        std::fprintf(stderr,
                                     "PC HID SDL3 gamepad opened: %s (vid=0x%04x pid=0x%04x type=%d accel=%d gyro=%d%s)\n",
                                     nm ? nm : "Gamepad", unsigned(vid), unsigned(pid), gtype,
                                     int(pad_accel), int(pad_gyro),
                                     vid == kVidValve ? " [Steam Controller]" : "");
                    }
                }
                if (ids && sdl.Free) sdl.Free(ids);
                if (!pad) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    continue;
                }
            }

            // Snapshot buttons & axes for the input poll path.
            auto axis_f = [&](int axis) -> float {
                const int16_t raw = sdl.GetGamepadAxis(pad, axis);
                return raw >= 0 ? (static_cast<float>(raw) / 32767.0f)
                                : (static_cast<float>(raw) / 32768.0f);
            };
            PadSnapshot s{};
            s.connected = true;
            s.south  = sdl.GetGamepadButton(pad, kBtnSouth);
            s.east   = sdl.GetGamepadButton(pad, kBtnEast);
            s.west   = sdl.GetGamepadButton(pad, kBtnWest);
            s.north  = sdl.GetGamepadButton(pad, kBtnNorth);
            s.l3     = sdl.GetGamepadButton(pad, kBtnLeftStick);
            s.r3     = sdl.GetGamepadButton(pad, kBtnRightStick);
            s.l      = sdl.GetGamepadButton(pad, kBtnLeftShoulder);
            s.r      = sdl.GetGamepadButton(pad, kBtnRightShoulder);
            s.plus   = sdl.GetGamepadButton(pad, kBtnStart);
            s.minus  = sdl.GetGamepadButton(pad, kBtnBack);
            s.guide  = sdl.GetGamepadButton(pad, kBtnGuide);
            s.dpad_l = sdl.GetGamepadButton(pad, kBtnDpadLeft);
            s.dpad_u = sdl.GetGamepadButton(pad, kBtnDpadUp);
            s.dpad_r = sdl.GetGamepadButton(pad, kBtnDpadRight);
            s.dpad_d = sdl.GetGamepadButton(pad, kBtnDpadDown);
            s.lx     = axis_f(kAxisLeftX);
            s.ly     = axis_f(kAxisLeftY);
            s.rx     = axis_f(kAxisRightX);
            s.ry     = axis_f(kAxisRightY);
            s.lt     = axis_f(kAxisLeftTrigger);
            s.rt     = axis_f(kAxisRightTrigger);
            s.icon_style = pad_icon_style;
            {
                std::lock_guard lock(pad_mu);
                snapshot = s;
            }

            // Stream IMU samples into HostImuReader (Switch SixAxis coordinate frame).
            if (pad_accel || pad_gyro) {
                float a[3]{0.0f, 9.80665f, 0.0f};
                float g[3]{0.0f, 0.0f, 0.0f};
                if (pad_accel) sdl.GetGamepadSensorData(pad, kSdlSensorAccel, a, 3);
                if (pad_gyro) sdl.GetGamepadSensorData(pad, kSdlSensorGyro, g, 3);
                constexpr float kInvG = 1.0f / 9.80665f;
                const float acc_sw[3] = {-a[0] * kInvG, a[2] * kInvG, -a[1] * kInvG};
                const float rot_sw[3] = {g[0], -g[2], g[1]};
                ImuCallback cb;
                {
                    std::lock_guard lock(imu_mu);
                    cb = imu_cb;
                }
                if (cb) cb(acc_sw, rot_sw);
            }

            // Apply / refresh rumble on the SDL3 thread (persistent Switch HD Rumble semantics).
            if (sdl.RumbleGamepad) {
                DualMotorRumble want{0, 0};
                bool dirty = false;
                {
                    std::lock_guard lock(rumble_mu);
                    want = target_rumble;
                    dirty = rumble_dirty;
                    rumble_dirty = false;
                }
                const auto now = std::chrono::steady_clock::now();
                const bool active = (want.low != 0 || want.high != 0);
                const bool refresh = active && (now - last_rumble_sent) >= std::chrono::milliseconds(200);
                if (dirty || refresh) {
                    sdl.RumbleGamepad(pad, want.low, want.high, active ? 500u : 0u);
                    last_sent = want;
                    last_rumble_sent = now;
                } else if (!active && (last_sent.low != 0 || last_sent.high != 0)) {
                    sdl.RumbleGamepad(pad, 0, 0, 0);
                    last_sent = {0, 0};
                    last_rumble_sent = now;
                }
            }

            // The light bar: on a change, on a new pad, and once a second (a pad's own driver or
            // Steam may set it back). SDL ignores it on pads without an LED.
            if (sdl.SetGamepadLED) {
                const uint32_t want = led_rgb.load(std::memory_order_relaxed);
                const auto now = std::chrono::steady_clock::now();
                if (want != kNoLed && (want != led_sent || now - last_led_sent >= std::chrono::seconds(1))) {
                    sdl.SetGamepadLED(pad, uint8_t(want >> 16), uint8_t(want >> 8), uint8_t(want));
                    led_sent = want;
                    last_led_sent = now;
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    }
};

Sdl3GamepadManager::Sdl3GamepadManager() : impl_(new Impl()) {}
Sdl3GamepadManager::~Sdl3GamepadManager() { delete impl_; }

void Sdl3GamepadManager::ensure_started() {
    impl_->load_env_once();
    if (impl_->started.exchange(true)) return;
    std::thread([impl = impl_] { impl->thread_main(); }).detach();
}

void Sdl3GamepadManager::set_imu_callback(ImuCallback cb) {
    std::lock_guard lock(impl_->imu_mu);
    impl_->imu_cb = std::move(cb);
}

bool Sdl3GamepadManager::is_available() const {
    return impl_->available.load(std::memory_order_relaxed);
}

bool Sdl3GamepadManager::is_connected() const {
    return impl_->connected.load(std::memory_order_relaxed);
}

bool Sdl3GamepadManager::home_pressed() const {
    std::lock_guard lock(impl_->pad_mu);
    return impl_->snapshot.connected && impl_->snapshot.guide;
}

bool Sdl3GamepadManager::has_imu() const {
    return impl_->has_imu.load(std::memory_order_relaxed);
}

bool Sdl3GamepadManager::poll_pad(float deadzone, bool swap_ab,
                                  uint64_t &buttons, int32_t &lx, int32_t &ly,
                                  int32_t &rx, int32_t &ry, int &icon_style) const {
    PadSnapshot s{};
    std::string id;
    {
        std::lock_guard lock(impl_->pad_mu);
        if (!impl_->snapshot.connected) return false;
        s = impl_->snapshot;
        id = impl_->pad_id;
    }

    uint64_t b = 0;
    if (swap_ab ? s.south : s.east) b |= (1ull << 0);  // A (Switch East)
    if (swap_ab ? s.east : s.south) b |= (1ull << 1);  // B (Switch South)
    if (s.north) b |= (1ull << 2);                     // X (Switch North)
    if (s.west)  b |= (1ull << 3);                     // Y (Switch West)
    if (s.l3)    b |= (1ull << 4);
    if (s.r3)    b |= (1ull << 5);
    if (s.l)     b |= (1ull << 6);
    if (s.r)     b |= (1ull << 7);
    if (s.lt > 0.25f) b |= (1ull << 8);
    if (s.rt > 0.25f) b |= (1ull << 9);
    if (s.plus)   b |= (1ull << 10);
    if (s.minus)  b |= (1ull << 11);
    if (s.dpad_l) b |= (1ull << 12);
    if (s.dpad_u) b |= (1ull << 13);
    if (s.dpad_r) b |= (1ull << 14);
    if (s.dpad_d) b |= (1ull << 15);

    buttons = b;
    // Calibration first (when this controller has a saved profile), then the deadzone
    // the settings ask for; stickcal::store() keeps the two from ever stacking: a
    // profile owns its controller's deadzones, everything else takes the plain path.
    stickcal::store().process(id, true, s.lx, -s.ly, deadzone, lx, ly);
    stickcal::store().process(id, false, s.rx, -s.ry, deadzone, rx, ry);
    icon_style = s.icon_style;
    return true;
}

bool Sdl3GamepadManager::rumble_enabled() const {
    impl_->load_env_once();
    std::lock_guard lock(impl_->rumble_mu);
    return impl_->rumble_enabled;
}

void Sdl3GamepadManager::set_rumble_enabled(bool enabled) {
    impl_->load_env_once();
    std::lock_guard lock(impl_->rumble_mu);
    impl_->rumble_enabled = enabled;
    if (!enabled) {
        impl_->motor[0] = kIdleVibration;
        impl_->motor[1] = kIdleVibration;
    }
    impl_->update_rumble_locked();
}

void Sdl3GamepadManager::set_motor_vibration(int motor, const VibrationValue &value) {
    if (motor < 0 || motor > 1) return;
    impl_->load_env_once();
    std::lock_guard lock(impl_->rumble_mu);
    impl_->motor[motor] = sanitize_vibration(value);
    impl_->update_rumble_locked();
}

void Sdl3GamepadManager::set_motors_vibration(const VibrationValue *left, const VibrationValue *right) {
    impl_->load_env_once();
    std::lock_guard lock(impl_->rumble_mu);
    if (left) impl_->motor[0] = sanitize_vibration(*left);
    if (right) impl_->motor[1] = sanitize_vibration(*right);
    impl_->update_rumble_locked();
}

VibrationValue Sdl3GamepadManager::actual_vibration(int motor) const {
    if (motor < 0 || motor > 1) return kIdleVibration;
    impl_->load_env_once();
    std::lock_guard lock(impl_->rumble_mu);
    return impl_->rumble_enabled ? impl_->motor[motor] : kIdleVibration;
}

void Sdl3GamepadManager::set_led(uint32_t rgb) {
    impl_->led_rgb.store(rgb & 0xffffffu, std::memory_order_relaxed);
}

void Sdl3GamepadManager::stop_rumble() {
    impl_->load_env_once();
    std::lock_guard lock(impl_->rumble_mu);
    impl_->motor[0] = kIdleVibration;
    impl_->motor[1] = kIdleVibration;
    impl_->update_rumble_locked();
}

Sdl3GamepadManager &sdl3_gamepad() {
    static Sdl3GamepadManager instance;
    return instance;
}

} // namespace pc_aot
