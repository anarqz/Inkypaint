// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "kbm_input.h"
#include "ui_icons.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

int main() {
    using namespace pc_aot;

    // 1. Key name mapping (letters, modifiers, mouse buttons, scroll wheel).
    assert(KbmInput::code_from_name("W") == 87);
    assert(KbmInput::code_from_name("Left Shift") == 340);
    assert(KbmInput::code_from_name("Mouse Left") == kKbmMouseBase + 0);
    assert(KbmInput::code_from_name("Mouse Right") == kKbmMouseBase + 1);
    assert(KbmInput::code_from_name("Mouse Middle") == kKbmMouseBase + 2);
    assert(KbmInput::code_from_name("Mouse X1") == kKbmMouseBase + 3);
    assert(KbmInput::code_from_name("Mouse X2") == kKbmMouseBase + 4);
    assert(KbmInput::code_from_name("Wheel Up") == kKbmWheelUp);
    assert(KbmInput::code_from_name("Wheel Down") == kKbmWheelDown);
    assert(KbmInput::code_from_name("None") < 0);

    // 2. Circular stick clamping & radial deadzone.
    int32_t sx = 32767, sy = 32767;
    KbmInput::clamp_stick(sx, sy);
    const double mag = std::hypot(double(sx), double(sy));
    assert(mag <= 32768.0 && mag >= 32760.0);

    int32_t dx = 0, dy = 0;
    KbmInput::apply_radial_deadzone(0.10f, 0.05f, 0.20f, dx, dy);
    assert(dx == 0 && dy == 0);
    KbmInput::apply_radial_deadzone(1.0f, 0.0f, 0.20f, dx, dy);
    assert(dx == 32767 && dy == 0);

    // 2b. Physical gyro inversion: off is identity, horizontal flips yaw only, vertical flips
    // pitch with the accelerometer's Y (so fused tilt agrees), both is the XZ-plane mirror.
    {
        const float a0[3]{0.1f, 0.2f, -0.9f}, r0[3]{0.5f, -0.3f, 0.7f};
        auto run = [&](bool h, bool v, float a[3], float r[3]) {
            for (int i = 0; i < 3; ++i) { a[i] = a0[i]; r[i] = r0[i]; }
            KbmInput::apply_gyro_invert(h, v, a, r);
        };
        float a[3], r[3];
        run(false, false, a, r);
        for (int i = 0; i < 3; ++i) assert(a[i] == a0[i] && r[i] == r0[i]);
        run(true, false, a, r);
        assert(r[0] == r0[0] && r[1] == r0[1] && r[2] == -r0[2]);
        for (int i = 0; i < 3; ++i) assert(a[i] == a0[i]);
        run(false, true, a, r);
        assert(r[0] == -r0[0] && r[1] == r0[1] && r[2] == r0[2]);
        assert(a[0] == a0[0] && a[1] == -a0[1] && a[2] == a0[2]);
        run(true, true, a, r);
        assert(r[0] == -r0[0] && r[1] == r0[1] && r[2] == -r0[2]);
        assert(a[0] == a0[0] && a[1] == -a0[1] && a[2] == a0[2]);
        // The ini keys reach the settings.
        const auto ini = std::filesystem::temp_directory_path() / "inkypaint_gyro_invert_test.ini";
        { std::ofstream(ini) << "[Controls]\ngyro_invert_x=1\ngyro_invert_y=0\n"; }
        KbmInput k;
        assert(k.load_ini(ini));
        assert(k.settings().gyro_invert_x && !k.settings().gyro_invert_y);
        std::filesystem::remove(ini);
    }

    // 3. KbmInput gameplay vs menu layer, wheel hold, native look delta, gyro motion, and controller handoff.
    {
        // A build without the native camera's hooks: the mouse aims through motion instead.
        KbmInput unhooked;
        unhooked.apply_ini_entry("Keyboard and mouse", "native_mouse_camera", "1");
        unhooked.apply_ini_entry("Keyboard and mouse", "mouse_aim", "1");
        unhooked.on_mouse_moved(100.0f, -50.0f);
        assert(!unhooked.native_mouse_camera_active());
        assert(unhooked.mouse_motion_aim_active());
        assert(unhooked.sample_gyro_motion(5000000ull).valid);
        unhooked.note_controller_camera_activity();
        assert(!unhooked.mouse_motion_aim_active());
        assert(!unhooked.sample_gyro_motion(5000000ull).valid);
    }

    KbmInput kbm;
    kbm.set_native_mouse_camera_hooked(true);
    kbm.apply_ini_entry("Keyboard and mouse", "keyboard_mouse_enabled", "1");
    kbm.apply_ini_entry("Keyboard and mouse", "native_mouse_camera", "1");
    kbm.apply_ini_entry("Keyboard and mouse", "key_r", "Wheel Up");
    kbm.on_key(87, true); // W -> LS up
    kbm.on_mouse_button(0, true); // Mouse Left -> ZR
    kbm.on_wheel(1.0f); // Wheel Up -> R
    uint64_t btns = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    kbm.sample_pad(btns, lx, ly, rx, ry);
    assert((btns & KbmInput::control_bit(KBM_ZR)) != 0);
    assert((btns & KbmInput::control_bit(KBM_R)) != 0);
    assert(ly == 32767 && lx == 0);

    // Native mouse camera delta accumulation
    kbm.on_mouse_moved(12.5f, -4.0f);
    float ldx = 0.0f, ldy = 0.0f;
    assert(kbm.take_look_delta(ldx, ldy));
    assert(std::fabs(ldx - 12.5f) < 1e-4f && std::fabs(ldy + 4.0f) < 1e-4f);
    assert(kbm.take_look_delta(ldx, ldy));
    assert(ldx == 0.0f && ldy == 0.0f);

    // Gyro mouse aim mode when native_mouse_camera is off
    kbm.apply_ini_entry("Keyboard and mouse", "native_mouse_camera", "0");
    kbm.apply_ini_entry("Keyboard and mouse", "mouse_aim", "1");
    kbm.on_mouse_moved(100.0f, -50.0f);
    const auto mot = kbm.sample_gyro_motion(5000000ull);
    assert(mot.valid);
    assert(std::fabs(mot.gyro_rad[2]) > 0.0f);

    // Controller buttons and the left stick hold keys and mouse buttons back for 1.5s and show the
    // controller's icons, but the mouse keeps the camera and the capture: a Steam Deck aims with
    // its trackpad while its sticks and buttons play.
    kbm.apply_ini_entry("Keyboard and mouse", "native_mouse_camera", "1");
    assert(kbm.native_mouse_camera_active());
    assert(!kbm.using_controller());

    kbm.note_controller_activity(true, ICON_PS5, 1000000000ull);
    assert(!kbm.kbm_active());
    assert(kbm.using_controller());
    assert(kbm.active_icon_style() == ICON_PS5);
    assert(kbm.native_mouse_camera_active());
    assert(kbm.mouse_takeable());
    kbm.on_mouse_moved(3.0f, 1.0f);
    assert(kbm.take_look_delta(ldx, ldy));
    assert(std::fabs(ldx - 3.0f) < 1e-4f && std::fabs(ldy - 1.0f) < 1e-4f);
    assert(kbm.active_icon_style() == ICON_PS5); // icons stay the controller's while it plays

    // The right stick takes the camera: native mouse camera off, mouse motion dropped.
    kbm.note_controller_camera_activity();
    assert(!kbm.native_mouse_camera_active());
    kbm.on_mouse_moved(2.0f, 0.0f);
    assert(!kbm.take_look_delta(ldx, ldy));

    kbm.note_controller_activity(false, ICON_PS5, 3000000000ull); // +2.0s > 1.5s
    assert(kbm.kbm_active());
    assert(kbm.using_controller());             // stays on controller while aiming with it
    assert(!kbm.native_mouse_camera_active());  // native mouse cam stays off for the controller camera
    assert(!kbm.take_look_delta(ldx, ldy));
    assert(kbm.active_icon_style() == ICON_PS5); // stays PS5 while idle!

    kbm.on_key(87, true);
    assert(!kbm.using_controller());
    assert(kbm.active_icon_style() == ICON_KEYBOARD); // switches back on real KBM input!
    assert(!kbm.native_mouse_camera_active());       // a key does not move the camera
    kbm.on_mouse_moved(4.0f, 0.0f);                   // 2 + 4 px: the mouse takes the camera back
    assert(kbm.native_mouse_camera_active());

    // Deliberate physical controller gyro motion wakes controller mode after KBM cooldown
    kbm.note_controller_gyro_activity(UINT64_MAX);
    assert(kbm.using_controller());
    assert(!kbm.native_mouse_camera_active());
    assert(kbm.active_icon_style() == ICON_PS5);

    // Explicit window-click capture reactivates KBM + native mouse camera immediately
    kbm.activate_kbm();
    assert(!kbm.using_controller());
    assert(kbm.native_mouse_camera_active());
    assert(kbm.active_icon_style() == ICON_KEYBOARD);

    // Controller name / VID detection
    assert(KbmInput::detect_gamepad_icon_style("DualSense Wireless Controller", "") == ICON_PS5);
    assert(KbmInput::detect_gamepad_icon_style("Nintendo Switch Pro Controller", "") == ICON_SWITCH);
    assert(KbmInput::detect_gamepad_icon_style("Xbox Series X Controller", "") == ICON_XBOX);

    // 4. Short key names, Gameplay vs Menu primary binding selection, & dynamic icon pack parser
    assert(ui_icons_short_key_name("Left Shift,Mouse Right") == "LSHFT");
    assert(ui_icons_short_key_name("Return,F") == "ENT");
    assert(ui_icons_short_key_name("-") == "MINUS");
    assert(ui_icons_short_key_name("=") == "PLUS");
    assert(ui_icons_short_key_name("Mouse Left") == "M1");
    assert(ui_icons_short_key_name("Wheel Up") == "WUP");
    assert(ui_icons_short_key_name("Space") == "SPC");
    assert(ui_icons_short_key_name("None") == "----");

    {
        KbmInput layer_kbm;
        layer_kbm.set_native_mouse_camera_hooked(true);
        // Gameplay layer: picks first mapping from play bindings
        assert(layer_kbm.primary_binding_name(KBM_R) == "Mouse Right");
        assert(layer_kbm.primary_binding_name(KBM_L) == "L");
        assert(layer_kbm.primary_binding_name(KBM_B) == "Space");
        assert(layer_kbm.primary_binding_name(KBM_A) == "Return");
        // Menu layer: switches to first mapping from menu bindings (never alt mappings)
        layer_kbm.set_menu_active(true, 1000000000ull);
        assert(layer_kbm.primary_binding_name(KBM_R) == "E");
        assert(layer_kbm.primary_binding_name(KBM_L) == "Q");
        assert(layer_kbm.primary_binding_name(KBM_B) == "Backspace");
        assert(layer_kbm.primary_binding_name(KBM_A) == "Return");
        layer_kbm.apply_ini_entry("Keyboard and mouse", "menu_key_b", "Escape,Mouse Right");
        assert(layer_kbm.primary_binding_name(KBM_B) == "Escape");
        // Returning to gameplay restores gameplay bindings after menu hysteresis
        layer_kbm.set_menu_active(false, 2000000000ull);
        assert(layer_kbm.primary_binding_name(KBM_R) == "Mouse Right");
        assert(layer_kbm.primary_binding_name(KBM_B) == "Space");

        // Cumulative small mouse movements (e.g. 1000 Hz mouse) wake KBM from controller mode
        layer_kbm.note_controller_activity(true, ICON_PS5, 1000000000ull);
        layer_kbm.note_controller_activity(false, ICON_PS5, 3000000000ull);
        assert(layer_kbm.using_controller());
        for (int i = 0; i < 3; ++i) layer_kbm.on_mouse_moved(1.5f, 0.0f);
        assert(layer_kbm.using_controller());
        layer_kbm.on_mouse_moved(2.0f, 0.0f);
        assert(!layer_kbm.using_controller());
        assert(layer_kbm.native_mouse_camera_active());
    }

    const auto pack_dir = std::filesystem::temp_directory_path() / "inkypaint_icon_pack_test";
    std::error_code ec;
    std::filesystem::remove_all(pack_dir, ec);
    std::filesystem::create_directories(pack_dir, ec);

    // Write valid 100x90 ASTC 4x4 header + 9200 block bytes
    {
        std::vector<uint8_t> astc(16 + 25 * 23 * 16, 0);
        astc[0] = 0x13; astc[1] = 0xab; astc[2] = 0xa1; astc[3] = 0x5c;
        astc[4] = 4; astc[5] = 4; astc[6] = 1;
        astc[7] = 100; astc[10] = 90; astc[13] = 1;
        std::ofstream f(pack_dir / "key-M1.astc", std::ios::binary);
        f.write(reinterpret_cast<const char *>(astc.data()), static_cast<std::streamsize>(astc.size()));
    }
    // Write valid 100x100 RGBA glyph
    {
        std::vector<uint8_t> rgba(100 * 100 * 4, 255);
        std::ofstream f(pack_dir / "glyph-A.rgba", std::ios::binary);
        f.write(reinterpret_cast<const char *>(rgba.data()), static_cast<std::streamsize>(rgba.size()));
    }
    {
        std::ofstream f(pack_dir / "pack.txt");
        f << "labels keyboard\n"
          << "glyph A glyph-A.rgba\n"
          << "art M1 key-M1.astc 54\n"
          << "label A Enter\n";
    }
    const auto summary = ui_icons_inspect_pack(pack_dir);
    assert(summary.loaded);
    assert(summary.glyphs == 1);
    assert(summary.arts == 1);
    assert(summary.labels == 1);
    assert(summary.labels_keyboard);
    assert(!summary.buttons_pad);
    std::filesystem::remove_all(pack_dir, ec);

    std::cout << "aot-kbm-icons passed\n";
    return 0;
}
