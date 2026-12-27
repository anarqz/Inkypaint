// SPDX-License-Identifier: GPL-3.0-or-later
#include "kbm_input.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>

namespace pc_aot {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kBaseDegPerCount = 0.06f;
constexpr float kMaxGyroRevs = 4.75f;
constexpr float kMaxGyroPitchDeg = 80.0f;
constexpr int kWheelHoldSamples = 3;
constexpr uint64_t kControllerGraceNs = 1'500'000'000ull;
constexpr uint64_t kMenuHysteresisNs = 400'000'000ull;
constexpr uint64_t kGyroWakeKbmCooldownNs = 300'000'000ull;

uint64_t steady_now_ns() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

struct ControlSpec {
    const char *id;
    uint64_t bit;
    const char *play_default;
    const char *menu_default;
};

// Canonical control defaults (matches Qt launcher Controls remapper).
constexpr ControlSpec kControls[KBM_CONTROL_COUNT] = {
    {"a",        1ull << 0,  "Return,F",         "Return,Space,F"},
    {"b",        1ull << 1,  "Space,Mouse X1",   "Backspace,Mouse Right"},
    {"x",        1ull << 2,  "M,Tab",            "M,Tab"},
    {"y",        1ull << 3,  "Y,C",              "Y"},
    {"l",        1ull << 6,  "L",                "Q"},
    {"r",        1ull << 7,  "Mouse Right",      "E"},
    {"zl",       1ull << 8,  "Left Shift",       "None"},
    {"zr",       1ull << 9,  "Mouse Left",       "None"},
    {"plus",     1ull << 10, "G,=",              "G"},
    {"minus",    1ull << 11, "H,-",              "H"},
    {"l3",       1ull << 4,  "Left Ctrl",        "None"},
    {"r3",       1ull << 5,  "Q,E",              "None"},
    {"up",       1ull << 13, "Up,1",             "Up"},
    {"down",     1ull << 15, "Down,2",           "Down"},
    {"left",     1ull << 12, "Left,3",           "Left"},
    {"right",    1ull << 14, "Right,4",          "Right"},
    {"ls_up",    1ull << 41, "W",                "W"},
    {"ls_down",  1ull << 43, "S",                "S"},
    {"ls_left",  1ull << 40, "A",                "A"},
    {"ls_right", 1ull << 42, "D",                "D"},
    {"rs_up",    1ull << 45, "I",                "None"},
    {"rs_down",  1ull << 47, "K",                "None"},
    {"rs_left",  1ull << 44, "J",                "None"},
    {"rs_right", 1ull << 46, "O",                "None"},
    {"cursor",   0ull,       "Left Alt",         "Left Alt"},
};

std::string trim(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
    size_t b = sv.size();
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
    return std::string(sv.substr(a, b - a));
}

bool ieq(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

bool parse_bool(std::string_view v, bool fallback) {
    const std::string s = trim(v);
    if (s.empty()) return fallback;
    if (s == "1" || ieq(s, "true") || ieq(s, "on") || ieq(s, "yes")) return true;
    if (s == "0" || ieq(s, "false") || ieq(s, "off") || ieq(s, "no")) return false;
    return fallback;
}

int parse_int(std::string_view v, int fallback, int lo, int hi) {
    const std::string s = trim(v);
    if (s.empty()) return fallback;
    char *end = nullptr;
    const long val = std::strtol(s.c_str(), &end, 10);
    if (!end || end == s.c_str()) return fallback;
    return std::clamp(static_cast<int>(val), lo, hi);
}

float parse_float(std::string_view v, float fallback, float lo, float hi) {
    const std::string s = trim(v);
    if (s.empty()) return fallback;
    char *end = nullptr;
    const float val = std::strtof(s.c_str(), &end);
    if (!end || end == s.c_str() || !std::isfinite(val)) return fallback;
    return std::clamp(val, lo, hi);
}

int parse_icon_pack_name(std::string_view v, int fallback) {
    const std::string s = trim(v);
    if (s.empty()) return fallback;
    if (ieq(s, "switch") || ieq(s, "nintendo") || s == "0") return ICON_SWITCH;
    if (ieq(s, "ps5") || ieq(s, "playstation") || ieq(s, "ps") || s == "1") return ICON_PS5;
    if (ieq(s, "xbox") || s == "2") return ICON_XBOX;
    if (ieq(s, "keyboard") || ieq(s, "kbm") || s == "3") return ICON_KEYBOARD;
    return fallback;
}

void atomic_add_float(std::atomic<float> &target, float delta) {
    float cur = target.load(std::memory_order_relaxed);
    while (!target.compare_exchange_weak(cur, cur + delta, std::memory_order_relaxed)) {
    }
}

} // namespace

KbmInput::KbmInput() {
    for (int l = 0; l < 2; ++l)
        for (int c = 0; c < KBM_CONTROL_COUNT; ++c)
            for (int i = 0; i < kKbmMaxBindings; ++i)
                bound_[l][c][i] = -1;
}

const char *KbmInput::control_id(int control) {
    return (control >= 0 && control < KBM_CONTROL_COUNT) ? kControls[control].id : "";
}

const char *KbmInput::default_play_binding(int control) {
    return (control >= 0 && control < KBM_CONTROL_COUNT) ? kControls[control].play_default : "";
}

const char *KbmInput::default_menu_binding(int control) {
    return (control >= 0 && control < KBM_CONTROL_COUNT) ? kControls[control].menu_default : "";
}

uint64_t KbmInput::control_bit(int control) {
    return (control >= 0 && control < KBM_CONTROL_COUNT) ? kControls[control].bit : 0ull;
}

int KbmInput::code_from_name(std::string_view raw) {
    const std::string name = trim(raw);
    if (name.empty() || ieq(name, "none")) return -1;

    // Single printable ASCII characters (letters, digits, punctuation) match GLFW key constants.
    if (name.size() == 1) {
        const unsigned char ch = static_cast<unsigned char>(name[0]);
        if (ch >= 'a' && ch <= 'z') return static_cast<int>('A' + (ch - 'a'));
        if (ch >= 'A' && ch <= 'Z') return static_cast<int>(ch);
        if (ch >= '0' && ch <= '9') return static_cast<int>(ch);
        switch (ch) {
        case '\'': return 39;
        case ',': return 44;
        case '-': return 45;
        case '.': return 46;
        case '/': return 47;
        case ';': return 59;
        case '=': return 61;
        case '[': return 91;
        case '\\': return 92;
        case ']': return 93;
        case '`': return 96;
        default: break;
        }
    }

    // Function keys F1..F24 (GLFW_KEY_F1 = 290).
    if ((name[0] == 'F' || name[0] == 'f') && name.size() >= 2 && name.size() <= 3 &&
        std::isdigit(static_cast<unsigned char>(name[1]))) {
        const int n = std::atoi(name.c_str() + 1);
        if (n >= 1 && n <= 24) return 290 + (n - 1);
    }

    // Mouse buttons & wheel.
    if (ieq(name, "Mouse Left") || ieq(name, "LMB") || ieq(name, "M1")) return kKbmMouseBase + 0;
    if (ieq(name, "Mouse Right") || ieq(name, "RMB") || ieq(name, "M2")) return kKbmMouseBase + 1;
    if (ieq(name, "Mouse Middle") || ieq(name, "MMB") || ieq(name, "M3")) return kKbmMouseBase + 2;
    if (ieq(name, "Mouse X1") || ieq(name, "Mouse 4") || ieq(name, "M4")) return kKbmMouseBase + 3;
    if (ieq(name, "Mouse X2") || ieq(name, "Mouse 5") || ieq(name, "M5")) return kKbmMouseBase + 4;
    if (ieq(name, "Wheel Up") || ieq(name, "Scroll Up")) return kKbmWheelUp;
    if (ieq(name, "Wheel Down") || ieq(name, "Scroll Down")) return kKbmWheelDown;

    // Named keys (canonical SDL / Qt keynames.cpp spellings -> GLFW key constants).
    struct NamedKey { const char *n; int code; };
    static constexpr NamedKey kNamed[] = {
        {"Space", 32},
        {"Escape", 256}, {"Esc", 256},
        {"Return", 257}, {"Enter", 257},
        {"Tab", 258},
        {"Backspace", 259},
        {"Insert", 260},
        {"Delete", 261},
        {"Right", 262},
        {"Left", 263},
        {"Down", 264},
        {"Up", 265},
        {"PageUp", 266}, {"Page Up", 266},
        {"PageDown", 267}, {"Page Down", 267},
        {"Home", 268},
        {"End", 269},
        {"CapsLock", 280}, {"Caps Lock", 280},
        {"ScrollLock", 281}, {"Scroll Lock", 281},
        {"Numlock", 282}, {"Num Lock", 282},
        {"PrintScreen", 283}, {"Print Screen", 283},
        {"Pause", 284},
        {"Keypad 0", 320}, {"Keypad 1", 321}, {"Keypad 2", 322}, {"Keypad 3", 323}, {"Keypad 4", 324},
        {"Keypad 5", 325}, {"Keypad 6", 326}, {"Keypad 7", 327}, {"Keypad 8", 328}, {"Keypad 9", 329},
        {"Keypad .", 330}, {"Keypad /", 331}, {"Keypad *", 332}, {"Keypad -", 333}, {"Keypad +", 334},
        {"Keypad Enter", 335}, {"Keypad =", 336},
        {"Left Shift", 340}, {"LShift", 340},
        {"Left Ctrl", 341}, {"Left Control", 341}, {"LCtrl", 341},
        {"Left Alt", 342}, {"LAlt", 342},
        {"Left GUI", 343}, {"Left Super", 343}, {"Left Meta", 343},
        {"Right Shift", 344}, {"RShift", 344},
        {"Right Ctrl", 345}, {"Right Control", 345}, {"RCtrl", 345},
        {"Right Alt", 346}, {"RAlt", 346},
        {"Right GUI", 347}, {"Right Super", 347}, {"Right Meta", 347},
        {"Application", 348}, {"Menu", 348},
    };
    for (const auto &entry : kNamed) {
        if (ieq(name, entry.n)) return entry.code;
    }
    return -1;
}

void KbmInput::parse_binding_list(int layer, int control, std::string_view spec) {
    for (int i = 0; i < kKbmMaxBindings; ++i) bound_[layer][control][i] = -1;
    const std::string trimmed = trim(spec);
    if (trimmed.empty() || ieq(trimmed, "none")) return;
    int slot = 0;
    size_t pos = 0;
    while (pos <= trimmed.size() && slot < kKbmMaxBindings) {
        const size_t comma = trimmed.find(',', pos);
        const std::string_view tok = (comma == std::string::npos)
            ? std::string_view(trimmed).substr(pos)
            : std::string_view(trimmed).substr(pos, comma - pos);
        const int code = code_from_name(tok);
        if (code >= 0) bound_[layer][control][slot++] = code;
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
}

void KbmInput::rebind_locked() {
    for (int c = 0; c < KBM_CONTROL_COUNT; ++c) {
        const std::string &play = settings_.play_bindings[c];
        const std::string &menu = settings_.menu_bindings[c];
        parse_binding_list(0, c, play.empty() ? default_play_binding(c) : play);
        parse_binding_list(1, c, menu.empty() ? default_menu_binding(c) : menu);
    }
    bound_ready_ = true;
}

bool KbmInput::is_cursor_code_locked(int code) const {
    const int layer = in_menu_.load(std::memory_order_relaxed) ? 1 : 0;
    for (int i = 0; i < kKbmMaxBindings; ++i) {
        if (bound_[layer][KBM_CURSOR][i] == code) return true;
        if (bound_[0][KBM_CURSOR][i] == code) return true;
    }
    return false;
}

void KbmInput::apply_ini_entry(std::string_view section, std::string_view raw_key, std::string_view raw_val) {
    (void)section;
    const std::string key = trim(raw_key);
    const std::string val = trim(raw_val);
    if (key.empty()) return;

    if (ieq(key, "keyboard_mouse_enabled") || ieq(key, "keyboard_and_mouse_input")) {
        settings_.kbm_enabled = parse_bool(val, settings_.kbm_enabled);
        return;
    }
    if (ieq(key, "mouse_aim")) {
        settings_.mouse_aim = parse_bool(val, settings_.mouse_aim);
        return;
    }
    if (ieq(key, "native_mouse_camera")) {
        settings_.native_mouse_camera = parse_bool(val, settings_.native_mouse_camera);
        return;
    }
    if (ieq(key, "mouselook_sensitivity") || ieq(key, "camera_sensitivity")) {
        settings_.mouselook_sensitivity = parse_int(val, settings_.mouselook_sensitivity, 1, 1000);
        return;
    }
    if (ieq(key, "mouselook_vertical_sensitivity") || ieq(key, "camera_vertical_sensitivity")) {
        settings_.mouselook_vertical_sensitivity = parse_int(val, settings_.mouselook_vertical_sensitivity, 1, 1000);
        return;
    }
    if (ieq(key, "mouse_sensitivity")) {
        settings_.mouse_sensitivity = parse_int(val, settings_.mouse_sensitivity, 5, 1000);
        return;
    }
    if (ieq(key, "mouse_sensitivity_y") || ieq(key, "mouse_vertical_sensitivity")) {
        settings_.mouse_sensitivity_y = parse_int(val, settings_.mouse_sensitivity_y, 10, 400);
        return;
    }
    if (ieq(key, "mouse_invert_y") || ieq(key, "mouse_invert_vertical")) {
        settings_.mouse_invert_y = parse_bool(val, settings_.mouse_invert_y);
        return;
    }
    if (ieq(key, "mouse_in_menus")) {
        settings_.mouse_in_menus = parse_bool(val, settings_.mouse_in_menus);
        return;
    }
    if (ieq(key, "mouselook_up")) {
        settings_.mouselook_up = parse_float(val, settings_.mouselook_up, 5.0f, 89.0f);
        return;
    }
    if (ieq(key, "mouselook_down")) {
        settings_.mouselook_down = parse_float(val, settings_.mouselook_down, -89.0f, -5.0f);
        return;
    }
    if (ieq(key, "kbm_trace")) {
        settings_.kbm_trace = parse_bool(val, settings_.kbm_trace);
        return;
    }
    if (ieq(key, "mouselook_trace")) {
        settings_.mouselook_trace = parse_bool(val, settings_.mouselook_trace);
        return;
    }
    if (ieq(key, "gamepad_deadzone") || ieq(key, "deadzone")) {
        settings_.gamepad_deadzone = parse_int(val, settings_.gamepad_deadzone, 0, 40);
        return;
    }
    if (ieq(key, "touch")) {
        // ScarletNX's touch screen setting: 0 off, 1 fingers, 2 fingers and the mouse's left button.
        // The PC runtime has no finger input, so only 2 gives the game touches (from the mouse).
        settings_.mouse_touch = parse_int(val, settings_.mouse_touch ? 2 : 0, 0, 2) == 2;
        return;
    }
    if (ieq(key, "discord_presence_status")) {
        settings_.discord_presence_status = parse_bool(val, settings_.discord_presence_status);
        return;
    }
    if (ieq(key, "gyro_invert_x")) {
        settings_.gyro_invert_x = parse_bool(val, settings_.gyro_invert_x);
        return;
    }
    if (ieq(key, "gyro_invert_y")) {
        settings_.gyro_invert_y = parse_bool(val, settings_.gyro_invert_y);
        return;
    }
    if (ieq(key, "gamepad_swap_ab") || ieq(key, "swap_a_b")) {
        settings_.gamepad_swap_ab = parse_bool(val, settings_.gamepad_swap_ab);
        return;
    }
    if (ieq(key, "icon_pack") || ieq(key, "button_icon_pack")) {
        settings_.icon_pack = parse_icon_pack_name(val, settings_.icon_pack);
        return;
    }
    if (ieq(key, "icon_pack_custom")) {
        settings_.icon_pack_custom = val;
        return;
    }
    if (ieq(key, "icon_pack_follow")) {
        settings_.icon_pack_follow = parse_bool(val, settings_.icon_pack_follow);
        return;
    }

    if (key.size() > 4 && ieq(std::string_view(key).substr(0, 4), "key_")) {
        const std::string_view suffix = std::string_view(key).substr(4);
        for (int c = 0; c < KBM_CONTROL_COUNT; ++c) {
            if (ieq(suffix, kControls[c].id)) {
                settings_.play_bindings[c] = val;
                bound_ready_ = false;
                return;
            }
        }
    }
    if (key.size() > 9 && ieq(std::string_view(key).substr(0, 9), "menu_key_")) {
        const std::string_view suffix = std::string_view(key).substr(9);
        for (int c = 0; c < KBM_CONTROL_COUNT; ++c) {
            if (ieq(suffix, kControls[c].id)) {
                settings_.menu_bindings[c] = val;
                bound_ready_ = false;
                return;
            }
        }
    }
}

bool KbmInput::load_ini(const std::filesystem::path &ini_path) {
    std::ifstream file(ini_path);
    if (!file) return false;
    std::lock_guard lock(mutex_);
    std::string section;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string s = trim(line);
        if (s.empty() || s[0] == ';' || s[0] == '#') continue;
        if (s.front() == '[' && s.back() == ']') {
            section = trim(std::string_view(s).substr(1, s.size() - 2));
            continue;
        }
        const size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        apply_ini_entry(section, std::string_view(s).substr(0, eq), std::string_view(s).substr(eq + 1));
    }
    rebind_locked();
    return true;
}

void KbmInput::configure_from_env() {
    if (const char *ini = std::getenv("DM_PC_SETTINGS_INI"); ini && *ini) {
        load_ini(std::filesystem::path(ini));
    }
    std::lock_guard lock(mutex_);
    auto env_bool = [](const char *name, bool &dst) {
        if (const char *v = std::getenv(name); v && *v) dst = parse_bool(v, dst);
    };
    auto env_int = [](const char *name, int &dst, int lo, int hi) {
        if (const char *v = std::getenv(name); v && *v) dst = parse_int(v, dst, lo, hi);
    };
    env_bool("DM_PC_KBM", settings_.kbm_enabled);
    env_bool("DM_PC_MOUSE_AIM", settings_.mouse_aim);
    env_bool("DM_PC_NATIVE_MOUSE_CAMERA", settings_.native_mouse_camera);
    env_int("DM_PC_MOUSELOOK_SENS", settings_.mouselook_sensitivity, 1, 1000);
    env_int("DM_PC_MOUSELOOK_SENS_Y", settings_.mouselook_vertical_sensitivity, 1, 1000);
    env_int("DM_PC_MOUSE_SENS", settings_.mouse_sensitivity, 5, 1000);
    env_int("DM_PC_MOUSE_SENS_Y", settings_.mouse_sensitivity_y, 10, 400);
    env_bool("DM_PC_MOUSE_INVERT_Y", settings_.mouse_invert_y);
    env_bool("DM_PC_MOUSE_IN_MENUS", settings_.mouse_in_menus);
    env_int("DM_PC_DEADZONE", settings_.gamepad_deadzone, 0, 40);
    env_bool("DM_PC_SWAP_AB", settings_.gamepad_swap_ab);
    env_bool("DM_PC_GYRO_INVERT_X", settings_.gyro_invert_x);
    env_bool("DM_PC_GYRO_INVERT_Y", settings_.gyro_invert_y);
    env_bool("DM_PC_MOUSE_TOUCH", settings_.mouse_touch);
    env_bool("DM_PC_KBM_TRACE", settings_.kbm_trace);
    env_bool("DM_PC_MOUSELOOK_TRACE", settings_.mouselook_trace);
    if (const char *v = std::getenv("DM_ICON_PACK"); v && *v)
        settings_.icon_pack = parse_icon_pack_name(v, settings_.icon_pack);
    if (const char *v = std::getenv("DM_ICON_PACK_CUSTOM"); v && *v)
        settings_.icon_pack_custom = trim(v);
    env_bool("DM_ICON_PACK_FOLLOW", settings_.icon_pack_follow);
    rebind_locked();
    kbm_blocked_.store(!settings_.kbm_enabled, std::memory_order_relaxed);
    std::cerr << "[PC Input] kbm=" << (settings_.kbm_enabled ? 1 : 0)
              << " mouse_aim=" << (settings_.mouse_aim ? 1 : 0)
              << " native_mouse_cam=" << (settings_.native_mouse_camera ? 1 : 0)
              << " sens=" << settings_.mouselook_sensitivity << "/" << settings_.mouselook_vertical_sensitivity
              << " gyro_sens=" << settings_.mouse_sensitivity << "/" << settings_.mouse_sensitivity_y
              << " invert_y=" << (settings_.mouse_invert_y ? 1 : 0)
              << " deadzone=" << settings_.gamepad_deadzone << "%"
              << " swap_ab=" << (settings_.gamepad_swap_ab ? 1 : 0)
              << " gyro_invert=" << (settings_.gyro_invert_x ? 1 : 0) << "/" << (settings_.gyro_invert_y ? 1 : 0)
              << "\n";
}

std::string KbmInput::primary_binding_name(int control) const {
    if (control < 0 || control >= KBM_CONTROL_COUNT) return {};
    std::lock_guard lock(mutex_);
    const bool menu = in_menu_.load(std::memory_order_relaxed);
    const std::string &custom = menu ? settings_.menu_bindings[control] : settings_.play_bindings[control];
    const std::string_view full = custom.empty()
        ? std::string_view(menu ? default_menu_binding(control) : default_play_binding(control))
        : std::string_view(custom);
    const size_t comma = full.find(',');
    return trim(comma == std::string_view::npos ? full : full.substr(0, comma));
}

void KbmInput::set_menu_active(bool on, uint64_t now_ns) {
    std::lock_guard lock(mutex_);
    if (on) {
        menu_last_on_ns_ = now_ns;
        in_menu_.store(true, std::memory_order_relaxed);
    } else if (in_menu_.load(std::memory_order_relaxed) &&
               now_ns >= menu_last_on_ns_ && (now_ns - menu_last_on_ns_) >= kMenuHysteresisNs) {
        in_menu_.store(false, std::memory_order_relaxed);
    }
}

void KbmInput::note_controller_activity(bool active, int pad_icon_style, uint64_t now_ns) {
    std::lock_guard lock(mutex_);
    if (pad_icon_style >= 0) pad_style_.store(pad_icon_style, std::memory_order_relaxed);
    else {
        pad_style_.store(-1, std::memory_order_relaxed);
        prefer_pad_.store(false, std::memory_order_relaxed);
    }
    if (active) {
        last_pad_ns_ = now_ns;
        pad_seen_ = true;
        if (pad_icon_style >= 0) prefer_pad_.store(true, std::memory_order_relaxed);
    }
    // Keys, mouse buttons and the wheel wait while the controller is in use (a Steam desktop
    // layout sends keys for the same buttons); mouse motion does not (on_mouse_moved).
    const bool blocked = !settings_.kbm_enabled ||
                         (pad_seen_ && now_ns >= last_pad_ns_ && (now_ns - last_pad_ns_) < kControllerGraceNs);
    const bool prev = kbm_blocked_.exchange(blocked, std::memory_order_relaxed);
    if (blocked != prev) {
        std::memset(held_, 0, sizeof held_);
        wheel_left_[0] = wheel_left_[1] = 0;
    }
}

void KbmInput::camera_to_controller_locked() {
    mouse_wake_px_.store(0.0f, std::memory_order_relaxed);
    if (!mouse_camera_.exchange(false, std::memory_order_relaxed)) return;
    moved_x_ = moved_y_ = 0.0f;
    owed_yaw_ = owed_pitch_ = pitch_deg_ = 0.0f;
    look_x_.store(0.0f, std::memory_order_relaxed);
    look_y_.store(0.0f, std::memory_order_relaxed);
}

void KbmInput::note_controller_camera_activity() {
    std::lock_guard lock(mutex_);
    camera_to_controller_locked();
}

void KbmInput::note_controller_gyro_activity(uint64_t now_ns) {
    if (pad_style_.load(std::memory_order_relaxed) < 0) return;
    const uint64_t now = now_ns ? now_ns : steady_now_ns();
    const uint64_t last_kbm = last_kbm_steady_ns_.load(std::memory_order_relaxed);
    if (last_kbm && now >= last_kbm && (now - last_kbm) < kGyroWakeKbmCooldownNs) return;
    prefer_pad_.store(true, std::memory_order_relaxed);
    std::lock_guard lock(mutex_);
    camera_to_controller_locked();
}

void KbmInput::activate_kbm() {
    if (!settings_.kbm_enabled) return;
    mouse_camera_.store(true, std::memory_order_relaxed);
    if (!kbm_blocked_.load(std::memory_order_relaxed)) prefer_pad_.store(false, std::memory_order_relaxed);
    last_kbm_steady_ns_.store(steady_now_ns(), std::memory_order_relaxed);
}

bool KbmInput::kbm_active() const {
    return settings_.kbm_enabled && !kbm_blocked_.load(std::memory_order_relaxed);
}

bool KbmInput::using_controller() const {
    if (!settings_.kbm_enabled || kbm_blocked_.load(std::memory_order_relaxed)) return true;
    return prefer_pad_.load(std::memory_order_relaxed) &&
           pad_style_.load(std::memory_order_relaxed) >= 0;
}

bool KbmInput::native_mouse_camera_active() const {
    return native_camera() && settings_.kbm_enabled && mouse_camera_.load(std::memory_order_relaxed);
}

bool KbmInput::mouse_motion_aim_active() const {
    return !native_camera() && settings_.mouse_aim && settings_.kbm_enabled &&
           mouse_camera_.load(std::memory_order_relaxed);
}

bool KbmInput::mouse_takeable() const {
    if (!settings_.kbm_enabled) return false;
    if (!settings_.mouse_aim && !native_camera()) return false;
    if (settings_.mouse_in_menus && in_menu_.load(std::memory_order_relaxed)) return false;
    return true;
}

int KbmInput::active_icon_style() const {
    const int ps = pad_style_.load(std::memory_order_relaxed);
    if (using_controller()) {
        return ps >= 0 ? ps : ICON_SWITCH;
    }
    return ICON_KEYBOARD;
}

bool KbmInput::on_key(int glfw_key, bool down) {
    if (glfw_key < 0 || glfw_key >= kKbmMouseBase) return false;
    std::lock_guard lock(mutex_);
    if (!settings_.kbm_enabled || kbm_blocked_.load(std::memory_order_relaxed)) return false;
    if (down) {
        prefer_pad_.store(false, std::memory_order_relaxed);
        last_kbm_steady_ns_.store(steady_now_ns(), std::memory_order_relaxed);
    }
    if (!bound_ready_) rebind_locked();
    const bool was = held_[glfw_key] != 0;
    held_[glfw_key] = down ? 1 : 0;
    return down && !was && is_cursor_code_locked(glfw_key);
}

bool KbmInput::on_mouse_button(int glfw_button, bool down) {
    if (glfw_button < 0 || glfw_button >= 8) return false;
    const int code = kKbmMouseBase + glfw_button;
    std::lock_guard lock(mutex_);
    if (!settings_.kbm_enabled || kbm_blocked_.load(std::memory_order_relaxed)) return false;
    if (down) {
        prefer_pad_.store(false, std::memory_order_relaxed);
        last_kbm_steady_ns_.store(steady_now_ns(), std::memory_order_relaxed);
    }
    if (!bound_ready_) rebind_locked();
    const bool was = held_[code] != 0;
    held_[code] = down ? 1 : 0;
    return down && !was && is_cursor_code_locked(code);
}

void KbmInput::on_wheel(float y_offset) {
    std::lock_guard lock(mutex_);
    if (!settings_.kbm_enabled || kbm_blocked_.load(std::memory_order_relaxed)) return;
    prefer_pad_.store(false, std::memory_order_relaxed);
    last_kbm_steady_ns_.store(steady_now_ns(), std::memory_order_relaxed);
    if (y_offset > 0.0f) wheel_left_[0] = kWheelHoldSamples;
    else if (y_offset < 0.0f) wheel_left_[1] = kWheelHoldSamples;
}

void KbmInput::on_mouse_moved(float dx, float dy) {
    // Mouse motion is not held back while the controller is in use, only keys and buttons are:
    // a Steam Deck plays with its trackpad as the mouse and its sticks and buttons as a gamepad
    // at once. The camera is the mouse's or the controller's: the right stick and gyro take it
    // (note_controller_camera_activity, note_controller_gyro_activity), and 6 px of mouse motion
    // take it back; with the controller idle that also brings back the keyboard's icons.
    if (!settings_.kbm_enabled) return;
    const float mag = std::fabs(dx) + std::fabs(dy);
    if (mag > 0.0f) {
        const bool blocked = kbm_blocked_.load(std::memory_order_relaxed);
        if (mouse_camera_.load(std::memory_order_relaxed) && (blocked || !using_controller())) {
            last_kbm_steady_ns_.store(steady_now_ns(), std::memory_order_relaxed);
        } else {
            atomic_add_float(mouse_wake_px_, mag);
            if (mouse_wake_px_.load(std::memory_order_relaxed) >= 6.0f) {
                mouse_camera_.store(true, std::memory_order_relaxed);
                if (!blocked) prefer_pad_.store(false, std::memory_order_relaxed);
                mouse_wake_px_.store(0.0f, std::memory_order_relaxed);
                last_kbm_steady_ns_.store(steady_now_ns(), std::memory_order_relaxed);
            }
        }
    }
    const bool camera = mouse_camera_.load(std::memory_order_relaxed);
    if (native_camera()) {
        if (camera) {
            atomic_add_float(look_x_, dx);
            atomic_add_float(look_y_, dy);
        }
        return;
    }
    if (!settings_.mouse_aim || !camera) return;
    std::lock_guard lock(mutex_);
    moved_x_ += dx;
    moved_y_ += dy;
}

void KbmInput::release_all() {
    std::lock_guard lock(mutex_);
    std::memset(held_, 0, sizeof held_);
    wheel_left_[0] = wheel_left_[1] = 0;
    moved_x_ = moved_y_ = 0.0f;
    touch_down_ = false;
}

void KbmInput::release_mouse_buttons() {
    std::lock_guard lock(mutex_);
    for (int b = 0; b < 8; ++b) held_[kKbmMouseBase + b] = 0;
    wheel_left_[0] = wheel_left_[1] = 0;
    touch_down_ = false;
}

void KbmInput::note_touch_button(bool down) {
    std::lock_guard lock(mutex_);
    if (down && !touch_down_) ++touch_press_;
    touch_down_ = down;
}

bool KbmInput::touch_state(float &nx, float &ny, uint32_t &press) const {
    std::lock_guard lock(mutex_);
    nx = ptr_nx_;
    ny = ptr_ny_;
    press = touch_press_;
    return touch_down_ && ptr_valid_ && settings_.mouse_touch && settings_.kbm_enabled &&
           !overlay_open_.load(std::memory_order_relaxed);
}

void KbmInput::reset_aim() {
    std::lock_guard lock(mutex_);
    owed_yaw_ = owed_pitch_ = pitch_deg_ = 0.0f;
    moved_x_ = moved_y_ = 0.0f;
    look_x_.store(0.0f, std::memory_order_relaxed);
    look_y_.store(0.0f, std::memory_order_relaxed);
}

void KbmInput::clamp_stick(int32_t &x, int32_t &y) {
    const double dx = static_cast<double>(x);
    const double dy = static_cast<double>(y);
    const double len = std::hypot(dx, dy);
    if (len > 32767.0) {
        const double s = 32767.0 / len;
        x = static_cast<int32_t>(std::lround(dx * s));
        y = static_cast<int32_t>(std::lround(dy * s));
    }
}

void KbmInput::apply_gyro_invert(bool horizontal, bool vertical, float acc[3], float rot[3]) {
    if (horizontal) rot[2] = -rot[2];
    if (vertical) {
        rot[0] = -rot[0];
        acc[1] = -acc[1];
    }
}

void KbmInput::apply_radial_deadzone(float x, float y, float deadzone, int32_t &out_x, int32_t &out_y) {
    const float len = std::hypot(x, y);
    if (len <= deadzone || deadzone >= 0.99f) {
        out_x = 0;
        out_y = 0;
        return;
    }
    const float mag = std::min(1.0f, (len - deadzone) / (1.0f - deadzone));
    const float s = (mag / len) * 32767.0f;
    out_x = static_cast<int32_t>(std::lround(x * s));
    out_y = static_cast<int32_t>(std::lround(y * s));
    clamp_stick(out_x, out_y);
}

void KbmInput::sample_pad(uint64_t &buttons, int32_t &lx, int32_t &ly, int32_t &rx, int32_t &ry) {
    buttons = 0;
    lx = ly = rx = ry = 0;
    std::lock_guard lock(mutex_);
    if (!settings_.kbm_enabled || kbm_blocked_.load(std::memory_order_relaxed)) return;
    if (!bound_ready_) rebind_locked();

    held_[kKbmWheelUp] = wheel_left_[0] > 0 ? 1 : 0;
    held_[kKbmWheelDown] = wheel_left_[1] > 0 ? 1 : 0;

    const int layer = in_menu_.load(std::memory_order_relaxed) ? 1 : 0;
    uint64_t bits = 0;
    for (int c = 0; c < KBM_CONTROL_COUNT; ++c) {
        const uint64_t bit = kControls[c].bit;
        if (!bit) continue;
        for (int i = 0; i < kKbmMaxBindings; ++i) {
            const int code = bound_[layer][c][i];
            if (code >= 0 && code < kKbmCodeCount && held_[code]) {
                bits |= bit;
                break;
            }
        }
    }
    for (int w = 0; w < 2; ++w) {
        if (wheel_left_[w] > 0) --wheel_left_[w];
    }

    buttons = bits & 0xFFFFull;
    lx = ((bits & (1ull << 42)) ? 32767 : 0) - ((bits & (1ull << 40)) ? 32767 : 0);
    ly = ((bits & (1ull << 41)) ? 32767 : 0) - ((bits & (1ull << 43)) ? 32767 : 0);
    rx = ((bits & (1ull << 46)) ? 32767 : 0) - ((bits & (1ull << 44)) ? 32767 : 0);
    ry = ((bits & (1ull << 45)) ? 32767 : 0) - ((bits & (1ull << 47)) ? 32767 : 0);
    clamp_stick(lx, ly);
    clamp_stick(rx, ry);

    if (settings_.kbm_trace) {
        static uint64_t last_bits = 0;
        if (bits != last_bits) {
            std::fprintf(stderr, "[PC KBM] bits 0x%016llx -> 0x%016llx (menu=%d)\n",
                         static_cast<unsigned long long>(last_bits),
                         static_cast<unsigned long long>(bits), layer);
            last_bits = bits;
        }
    }
}

bool KbmInput::take_look_delta(float &dx, float &dy) {
    dx = look_x_.exchange(0.0f, std::memory_order_relaxed);
    dy = look_y_.exchange(0.0f, std::memory_order_relaxed);
    if (native_mouse_camera_active()) return true;
    dx = dy = 0.0f;
    return false;
}

KbmMotionSample KbmInput::sample_gyro_motion(uint64_t dt_ns) {
    KbmMotionSample out{};
    std::lock_guard lock(mutex_);
    if (!settings_.kbm_enabled || !mouse_camera_.load(std::memory_order_relaxed) || !settings_.mouse_aim) {
        owed_yaw_ = owed_pitch_ = pitch_deg_ = 0.0f;
        moved_x_ = moved_y_ = 0.0f;
        return out;
    }
    if (native_camera()) return out;

    const uint64_t clamped_ns = std::clamp<uint64_t>(dt_ns, 1'000'000ull, 50'000'000ull);
    const float dt = static_cast<float>(clamped_ns) * 1e-9f;
    const float scale = kBaseDegPerCount * static_cast<float>(settings_.mouse_sensitivity) / 100.0f;
    const float sy = static_cast<float>(settings_.mouse_sensitivity_y) / 100.0f;
    const float inv = settings_.mouse_invert_y ? -1.0f : 1.0f;

    owed_yaw_ -= moved_x_ * scale;
    owed_pitch_ -= moved_y_ * scale * sy * inv;
    moved_x_ = moved_y_ = 0.0f;

    const float size = std::hypot(owed_yaw_, owed_pitch_);
    const float max_step = kMaxGyroRevs * 360.0f * dt;
    const float share = (size > max_step && size > 0.0f) ? (max_step / size) : 1.0f;
    const float yaw = owed_yaw_ * share;
    float up = owed_pitch_ * share;
    owed_yaw_ -= yaw;
    owed_pitch_ -= up;

    const float before = pitch_deg_;
    pitch_deg_ = std::clamp(pitch_deg_ + up, -kMaxGyroPitchDeg, kMaxGyroPitchDeg);
    if (pitch_deg_ != before + up) owed_pitch_ = 0.0f;
    up = pitch_deg_ - before;

    // Convert deg/s -> rad/s for HostImuReader's Switch-frame motion_update().
    const float rad_yaw = (yaw * (kPi / 180.0f)) / dt;
    const float rad_pitch = (up * (kPi / 180.0f)) / dt;
    const float rp = pitch_deg_ * (kPi / 180.0f);

    out.valid = true;
    out.acc[0] = 0.0f;
    out.acc[1] = -std::sin(rp);
    out.acc[2] = -std::cos(rp);
    out.gyro_rad[0] = rad_pitch;
    out.gyro_rad[1] = rad_yaw * std::sin(rp);
    out.gyro_rad[2] = rad_yaw * std::cos(rp);
    return out;
}

void KbmInput::set_pointer_pos(float nx, float ny, bool valid) {
    std::lock_guard lock(mutex_);
    ptr_nx_ = std::clamp(nx, 0.0f, 1.0f);
    ptr_ny_ = std::clamp(ny, 0.0f, 1.0f);
    ptr_valid_ = valid;
}

void KbmInput::on_menu_click(bool down) {
    std::lock_guard lock(mutex_);
    if (down && settings_.kbm_enabled && !kbm_blocked_.load(std::memory_order_relaxed)) {
        prefer_pad_.store(false, std::memory_order_relaxed);
        last_kbm_steady_ns_.store(steady_now_ns(), std::memory_order_relaxed);
    }
    ptr_click_down_ = down;
}

bool KbmInput::get_pointer_state(float &nx, float &ny, bool &click_down) {
    std::lock_guard lock(mutex_);
    nx = ptr_nx_;
    ny = ptr_ny_;
    click_down = ptr_click_down_;
    return ptr_valid_;
}

int KbmInput::detect_gamepad_icon_style(const char *name, const char *guid) {
    // SDL/GLFW GUID stores USB VID in bytes 4..5 little-endian (hex chars 8..11: e.g. 4c05 = 0x054c Sony).
    if (guid && std::strlen(guid) >= 12) {
        std::string g(guid, 12);
        for (char &ch : g) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        const std::string vid = g.substr(8, 4);
        if (vid == "4c05") return ICON_PS5;     // Sony (0x054c)
        if (vid == "5e04") return ICON_XBOX;    // Microsoft (0x045e)
        if (vid == "de28") return ICON_XBOX;    // Valve Steam Controller / Steam Deck (0x28de)
        if (vid == "7e05") return ICON_SWITCH;  // Nintendo (0x057e)
    }
    if (name && *name) {
        std::string low(name);
        for (char &ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (low.find("dualsense") != std::string::npos || low.find("dualshock") != std::string::npos ||
            low.find("playstation") != std::string::npos || low.find("ps5") != std::string::npos ||
            low.find("ps4") != std::string::npos || low.find("ps3") != std::string::npos ||
            low.find("sony") != std::string::npos)
            return ICON_PS5;
        if (low.find("xbox") != std::string::npos || low.find("xinput") != std::string::npos ||
            low.find("microsoft") != std::string::npos || low.find("steam") != std::string::npos ||
            low.find("valve") != std::string::npos)
            return ICON_XBOX;
        if (low.find("nintendo") != std::string::npos || low.find("switch") != std::string::npos ||
            low.find("pro controller") != std::string::npos || low.find("joy-con") != std::string::npos)
            return ICON_SWITCH;
    }
    return ICON_SWITCH;
}

KbmInput &global_kbm_input() {
    static KbmInput instance;
    return instance;
}

} // namespace pc_aot
