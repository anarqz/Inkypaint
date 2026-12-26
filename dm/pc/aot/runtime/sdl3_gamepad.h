// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <functional>

namespace pc_aot {

// Matches Horizon nn::hid::VibrationValue (16 bytes).
struct VibrationValue {
    float amplitude_low = 0.0f;
    float frequency_low = 160.0f;
    float amplitude_high = 0.0f;
    float frequency_high = 320.0f;
};
static_assert(sizeof(VibrationValue) == 16);

struct DualMotorRumble {
    uint16_t low = 0;
    uint16_t high = 0;
};

// Pure helper: convert Switch left/right HD Rumble channels into standard dual-motor intensities.
DualMotorRumble map_hd_rumble_to_dual_motor(
    const VibrationValue &left, const VibrationValue &right, float gain = 1.0f);

// Pure helper: identify UI button icon style (KbmInput ICON_*) from USB VID, SDL_GamepadType, and name.
int detect_sdl3_gamepad_icon_style(uint16_t vendor_id, int sdl_gamepad_type, const char *name);

// Cross-platform dynamic SDL3 gamepad, Steam Controller HIDAPI, IMU, and rumble manager.
// Loads libSDL3.so.0 (Linux) or SDL3.dll (Windows) at runtime with zero hard link dependency.
class Sdl3GamepadManager {
public:
    using ImuCallback = std::function<void(const float acc_sw[3], const float rot_sw[3])>;

    Sdl3GamepadManager();
    ~Sdl3GamepadManager();

    // Start background SDL3 polling thread once (safe to call from multiple threads).
    void ensure_started();

    // Register callback invoked from the SDL3 polling thread for each Switch-frame IMU sample.
    void set_imu_callback(ImuCallback cb);

    // True once SDL3 dynamic library loaded and initialized its gamepad subsystem.
    bool is_available() const;

    // True when an SDL3 gamepad (including Valve Steam Controller via HIDAPI) is connected.
    bool is_connected() const;

    // The Home / Guide button. The Switch's Home button is not an Npad bit (Horizon
    // handles it outside the game), so it is kept out of poll_pad's buttons; the
    // in-game overlay uses it as its toggle.
    bool home_pressed() const;

    // True when the active SDL3 gamepad has active accelerometer or gyroscope streaming.
    bool has_imu() const;

    // Poll current SDL3 gamepad buttons & sticks mapped to Switch Npad format.
    // Returns false if no SDL3 gamepad is connected (caller should fall back to GLFW).
    bool poll_pad(float deadzone, bool swap_ab,
                  uint64_t &buttons, int32_t &lx, int32_t &ly,
                  int32_t &rx, int32_t &ry, int &icon_style) const;

    // Controller vibration / rumble controls (persistent per-motor state, Switch HD Rumble ABI).
    bool rumble_enabled() const;
    void set_rumble_enabled(bool enabled);
    void set_motor_vibration(int motor, const VibrationValue &value);
    void set_motors_vibration(const VibrationValue *left, const VibrationValue *right);
    VibrationValue actual_vibration(int motor) const;
    void stop_rumble();

    // The light bar of a pad that has one (DualSense, DualShock 4), 0xRRGGBB. Applied on the SDL3
    // thread through SDL_SetGamepadLED when it changes, when a pad connects, and once a second;
    // nothing when the SDL3 library lacks that function.
    void set_led(uint32_t rgb);

private:
    struct Impl;
    Impl *impl_;
};

Sdl3GamepadManager &sdl3_gamepad();

} // namespace pc_aot
