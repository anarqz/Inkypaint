// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

namespace pc_aot {

// Canonical control indices matching upstream Inkypaint settings.txt (`list kbm`).
enum KbmControl : int {
    KBM_A = 0,
    KBM_B = 1,
    KBM_X = 2,
    KBM_Y = 3,
    KBM_L = 4,
    KBM_R = 5,
    KBM_ZL = 6,
    KBM_ZR = 7,
    KBM_PLUS = 8,
    KBM_MINUS = 9,
    KBM_L3 = 10,
    KBM_R3 = 11,
    KBM_UP = 12,
    KBM_DOWN = 13,
    KBM_LEFT = 14,
    KBM_RIGHT = 15,
    KBM_LS_UP = 16,
    KBM_LS_DOWN = 17,
    KBM_LS_LEFT = 18,
    KBM_LS_RIGHT = 19,
    KBM_RS_UP = 20,
    KBM_RS_DOWN = 21,
    KBM_RS_LEFT = 22,
    KBM_RS_RIGHT = 23,
    KBM_CURSOR = 24,
    KBM_CONTROL_COUNT = 25,
};

// Icon styles matching upstream `INKYPAINT_ICON_*`.
enum IconStyle : int {
    ICON_SWITCH = 0,
    ICON_PS5 = 1,
    ICON_XBOX = 2,
    ICON_KEYBOARD = 3,
    ICON_PACK_COUNT = 4,
};

// Internal input codes: GLFW key codes 0..511, mouse buttons 512..519, wheel 520..521.
inline constexpr int kKbmMouseBase = 512;
inline constexpr int kKbmWheelUp = kKbmMouseBase + 8;
inline constexpr int kKbmWheelDown = kKbmMouseBase + 9;
inline constexpr int kKbmCodeCount = kKbmMouseBase + 10;
inline constexpr int kKbmMaxBindings = 4;

struct InputSettings {
    bool kbm_enabled = true;
    bool mouse_aim = true;
    bool native_mouse_camera = true;
    int mouselook_sensitivity = 100;           // 1..1000 (%)
    int mouselook_vertical_sensitivity = 100;  // 1..1000 (%)
    int mouse_sensitivity = 100;               // 5..1000 (%)
    int mouse_sensitivity_y = 100;             // 10..400 (%)
    bool mouse_invert_y = false;
    bool mouse_in_menus = true;
    bool mouse_touch = true;              // `touch` = 2: the left button on the free mouse touches the screen
    bool discord_presence_status = true;  // write <title>.presence.json for the launcher
    float mouselook_up = 60.0f;
    float mouselook_down = -80.0f;
    bool kbm_trace = false;
    bool mouselook_trace = false;

    // Controller settings
    int gamepad_deadzone = 20;  // 0..40 (%)
    bool gamepad_swap_ab = false;
    // Physical controller gyro inversion (KbmInput::apply_gyro_invert). The mouse-aim
    // gyro has its own mouse_invert_y and is not affected.
    bool gyro_invert_x = false;  // horizontal: yaw
    bool gyro_invert_y = false;  // vertical: pitch

    // Dynamic button icon settings
    int icon_pack = ICON_SWITCH;
    std::string icon_pack_custom;
    bool icon_pack_follow = true;

    // Binding strings (empty = default, "None" = unbound, comma-separated SDL names)
    std::array<std::string, KBM_CONTROL_COUNT> play_bindings{};
    std::array<std::string, KBM_CONTROL_COUNT> menu_bindings{};
};

struct KbmMotionSample {
    bool valid = false;
    float acc[3]{0.0f, 0.0f, -1.0f};      // Switch frame G ((0, 0, -1) flat)
    float gyro_rad[3]{0.0f, 0.0f, 0.0f};  // Switch frame rad/s (+X pitch up, +Y roll, +Z yaw left)
};

class KbmInput {
public:
    KbmInput();

    // Load settings from <title_id>.ini and/or DM_PC_* environment overrides.
    void configure_from_env();
    bool load_ini(const std::filesystem::path &ini_path);
    void apply_ini_entry(std::string_view section, std::string_view key, std::string_view value);

    const InputSettings &settings() const { return settings_; }

    // Key name / code helpers (canonical SDL names: "W", "Left Shift", "Mouse Left", "Wheel Up", ...)
    static int code_from_name(std::string_view name);
    static const char *control_id(int control);
    static const char *default_play_binding(int control);
    static const char *default_menu_binding(int control);
    static uint64_t control_bit(int control);

    // Primary binding text (or default) for dynamic button prompt icons.
    std::string primary_binding_name(int control) const;

    // Menu state & controller-priority handoff (1.5s grace period).
    void set_menu_active(bool on, uint64_t now_ns);
    bool menu_active() const { return in_menu_.load(std::memory_order_relaxed); }

    void note_controller_activity(bool active, int pad_icon_style, uint64_t now_ns);
    // The controller moved the camera (right stick); gyro motion, below, does too. The camera
    // stays the controller's until the mouse moves 6 px or a click captures it.
    void note_controller_camera_activity();
    void note_controller_gyro_activity(uint64_t now_ns = 0);
    void activate_kbm();
    bool kbm_active() const;
    bool using_controller() const;
    // The game build has the native mouse camera's hooks (run_module.cpp installs them for the
    // builds it knows). Without them native_mouse_camera falls back to mouse aim through motion.
    void set_native_mouse_camera_hooked(bool hooked) { native_camera_hooked_.store(hooked, std::memory_order_relaxed); }
    bool native_mouse_camera_active() const;
    // The mouse aims through the six-axis sensor now: a physical controller's own motion stays
    // out of it until a deliberate turn hands the camera back (note_controller_gyro_activity).
    bool mouse_motion_aim_active() const;
    bool mouse_takeable() const;
    int active_icon_style() const;

    // Input events from GLFW callbacks (thread-safe).
    // Returns true when the cursor-toggle binding was newly pressed.
    bool on_key(int glfw_key, bool down);
    // Returns true when the cursor-toggle binding was newly pressed.
    bool on_mouse_button(int glfw_button, bool down);
    void on_wheel(float y_offset);
    void on_mouse_moved(float dx, float dy);
    void release_all();
    void release_mouse_buttons();
    // The in-game overlay is open: the game gets no input, motion included.
    void set_overlay_open(bool open) { overlay_open_.store(open, std::memory_order_relaxed); }
    bool overlay_open() const { return overlay_open_.load(std::memory_order_relaxed); }
    void reset_aim();

    // Poll current KBM button mask + circularly clamped stick axes.
    void sample_pad(uint64_t &buttons, int32_t &lx, int32_t &ly, int32_t &rx, int32_t &ry);

    // Native mouse camera delta accumulator (atomic take).
    bool take_look_delta(float &dx, float &dy);

    // Gyro mouse aim (returns valid=true when mouse_aim && !native_mouse_camera and the mouse has the camera).
    KbmMotionSample sample_gyro_motion(uint64_t dt_ns);

    // UI menu pointer normalized coords (0..1) and click state.
    void set_pointer_pos(float nx, float ny, bool valid);
    void on_menu_click(bool down);
    bool get_pointer_state(float &nx, float &ny, bool &click_down);

    // The touch screen from the mouse: the left button pressed while the mouse is not captured
    // (the click that captures it is no touch). touch_state gives the pointer's place and a
    // counter of presses; true while it touches (not with the in-game overlay open).
    void note_touch_button(bool down);
    bool touch_state(float &nx, float &ny, uint32_t &press) const;

    // Circular stick clamping (radius 32767) and radial gamepad deadzone.
    static void clamp_stick(int32_t &x, int32_t &y);
    static void apply_radial_deadzone(float x, float y, float deadzone, int32_t &out_x, int32_t &out_y);
    // Invert a physical motion sample in the Switch SixAxis frame (acc in G, rot in rad/s,
    // +X pitch, +Y roll, +Z yaw). Horizontal negates the yaw rate; vertical negates the
    // pitch rate and the accelerometer's Y, so the tilt the fusion reads from gravity turns
    // the same way as the inverted gyro and its correction does not pull the pitch back.
    // Both together are an exact mirror of the controller across its XZ plane.
    static void apply_gyro_invert(bool horizontal, bool vertical, float acc[3], float rot[3]);
    static int detect_gamepad_icon_style(const char *name, const char *guid);

private:
    void rebind_locked();
    void camera_to_controller_locked();
    bool native_camera() const {
        return settings_.native_mouse_camera && native_camera_hooked_.load(std::memory_order_relaxed);
    }
    void parse_binding_list(int layer, int control, std::string_view spec);
    bool is_cursor_code_locked(int code) const;

    mutable std::mutex mutex_;
    std::atomic<bool> overlay_open_{false};
    InputSettings settings_{};
    bool bound_ready_ = false;
    int bound_[2][KBM_CONTROL_COUNT][kKbmMaxBindings]{};
    uint8_t held_[kKbmCodeCount]{};
    int wheel_left_[2]{0, 0};

    std::atomic_bool in_menu_{false};
    uint64_t menu_last_on_ns_ = 0;

    std::atomic_bool kbm_blocked_{false};
    std::atomic_bool prefer_pad_{false};  // the controller's icons
    std::atomic_bool mouse_camera_{false}; // the mouse, not the controller, moves the camera
    std::atomic_bool native_camera_hooked_{false};
    std::atomic<uint64_t> last_kbm_steady_ns_{0};
    bool pad_seen_ = false;
    uint64_t last_pad_ns_ = 0;
    std::atomic_int pad_style_{-1};

    // Gyro mouse aim state (protected by mutex_)
    float moved_x_ = 0.0f;
    float moved_y_ = 0.0f;
    float owed_yaw_ = 0.0f;
    float owed_pitch_ = 0.0f;
    float pitch_deg_ = 0.0f;

    // Native mouse camera atomic accumulators
    std::atomic<float> look_x_{0.0f};
    std::atomic<float> look_y_{0.0f};
    std::atomic<float> mouse_wake_px_{0.0f};

    // Menu pointer state (protected by mutex_)
    float ptr_nx_ = 0.5f;
    float ptr_ny_ = 0.5f;
    bool ptr_valid_ = false;
    bool ptr_click_down_ = false;
    bool touch_down_ = false;
    uint32_t touch_press_ = 0;
};

// Process-wide singleton accessed by VulkanNvnEngine, HidBoot, UiIcons, and Mouselook hooks.
KbmInput &global_kbm_input();

} // namespace pc_aot
