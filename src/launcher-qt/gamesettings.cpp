// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "gamesettings.h"
#include "keynames.h"
#include <QFileInfo>
#include <QMap>
#include <QNetworkInterface>
#include <QSet>

namespace {
QVariantMap option(const QString& value, const QString& label) { return {{"value", value}, {"label", label}}; }
QVariantMap setting(const QString& key, const QString& section, const QString& title, const QString& detail,
                    const QString& kind, const QString& def, bool nextLaunch, const QVariantList& options = {}) {
    return {{"key", key},   {"section", section}, {"title", title},           {"detail", detail},
            {"kind", kind}, {"default", def},     {"nextLaunch", nextLaunch}, {"options", options}};
}
// a control's keys (key_<id>, kbm.c): empty for the game's own default, which shows as fallback
QVariantMap key(const QString& id, const QString& title, const QString& fallback) {
    QVariantMap m = setting("key_" + id, "Keyboard and mouse", title, "", "key", "", false);
    m.insert("fallback", fallback);
    return m;
}
// a control's keys in the game's menus (menu_key_<id>, kbm.c)
QVariantMap menuKey(const QString& id, const QString& title, const QString& fallback) {
    QVariantMap m = setting("menu_key_" + id, "Keyboard and mouse", title, "", "key", "", false);
    m.insert("fallback", fallback);
    return m;
}
QVariantMap group(const QString& title, const QString& icon, const QVariantList& settings) {
    return {{"title", title}, {"icon", icon}, {"settings", settings}};
}

const QVariantList& catalog() {
    static const QVariantList groups = [] {
        QVariantList languages;
        // each language by its own name, never translated (the launcher's catalog of each: AppModel::catalogFor)
        const char* names[] = {"日本語", "English (US)", "Français", "Deutsch", "Italiano", "Español", "中文（中国）",
                               "한국어", "Nederlands", "Português", "Русский", "中文（台灣）", "English (UK)",
                               "Français (Canada)", "Español (Latinoamérica)", "简体中文", "繁體中文",
                               "Português (Brasil)"};
        for (int i = 0; i < int(sizeof names / sizeof *names); i++)
            languages.append(option(QString::number(i), QString::fromUtf8(names[i])));
        return QVariantList{
            group(QT_TR_NOOP("Profile"), "controls",
                  {setting("offline_player_name", "User", QT_TR_NOOP("Offline player name"), QT_TR_NOOP("Up to 32 UTF-8 bytes. Leave blank to use the profile name."), "text", "", true)}),
            group(QT_TR_NOOP("Display"), "display",
                  {setting("fullscreen", "Display", QT_TR_NOOP("Start in full screen"), QT_TR_NOOP("F11 or Alt+Enter switches while you play."),
                           "toggle", "0", true),
                   setting("docked", "Display", QT_TR_NOOP("TV mode"), QT_TR_NOOP("The console in its dock. Off plays as handheld, at 1280×720."),
                           "toggle", "1", true),
                   setting("adapt_aspect", "Graphics", QT_TR_NOOP("Fill wide windows"), QT_TR_NOOP("Widens the world to the window, the interface stays 16:9."), "toggle", "1", true),
                   setting("language", "Display", QT_TR_NOOP("Language"), QT_TR_NOOP("The launcher and the game."), "choice", "1", true, languages),
                   setting("stats", "Display", QT_TR_NOOP("Show stats"),
                           QT_TR_NOOP("Frames a second, frame times, and the processor, memory and GPU load, in a corner of "
                                      "the game. F12 switches it while you play."), "toggle", "0", false),
                   setting("stats_corner", "Display", QT_TR_NOOP("Stats corner"), "", "choice", "tl", false,
                           {option("tl", QT_TR_NOOP("Top left")), option("tr", QT_TR_NOOP("Top right")), option("bl", QT_TR_NOOP("Bottom left")),
                            option("br", QT_TR_NOOP("Bottom right"))}),
                   setting("tv_resolution", "Display", QT_TR_NOOP("TV mode picture"),
                           QT_TR_NOOP("The picture the game is told the TV shows in TV mode. A Switch game is told 1920×1080."),
                           "choice", "1", true,
                           {option("0", "1920×1080"), option("1", QT_TR_NOOP("Follow the display")), option("2", "3840×2160")})}),
            group(QT_TR_NOOP("Graphics"), "graphics",
                  {setting("resolution", "Graphics", QT_TR_NOOP("Resolution"), QT_TR_NOOP("Scale the 3D scene, keeping the interface at its normal resolution. 1× follows the game. Above 1× the game gets more graphics memory and uses at least 6 GB of memory."),
                           "choice", "1", true,
                           {option("0.25", "0.25×"), option("0.5", "0.5×"), option("0.75", "0.75×"), option("1", QT_TR_NOOP("1× (console)")),
                            option("1.5", "1.5×"), option("2", "2×"), option("3", "3×"), option("4", "4×")}),
                   setting("fps_limit", "Performance", QT_TR_NOOP("Frame rate"), QT_TR_NOOP("F4 turns the limit off and on while you play."),
                           "choice", "game", false,
                           {option("game", QT_TR_NOOP("As the game asks (60)")), option("30", "30 FPS"), option("100", "100 FPS"), option("120", "120 FPS"),
                            option("0", QT_TR_NOOP("Unlimited"))}),
                   setting("smooth_motion", "Performance", QT_TR_NOOP("Smooth motion (experimental)"), QT_TR_NOOP("Experimental interpolation with 60 Hz game logic. Uses the frame rate chosen above when it exceeds 60 FPS; otherwise targets 120. Requires GPU headroom."),
                           "toggle", "0", true),
                   setting("memory_fit_mode", "Performance", QT_TR_NOOP("Low memory start"), QT_TR_NOOP("Auto stops Raiders when the PC has less than about 10 GB of free memory to give it. Off starts it anyway. The game then uses swap if it needs more than the PC has, which can be slow."),
                           "choice", "0", true,
                           {option("0", QT_TR_NOOP("Auto (stop if memory is short)")), option("1", QT_TR_NOOP("Off (start anyway)"))}),
                   setting("vsync", "Graphics", "VSync", QT_TR_NOOP("Waits for the display: no tearing."), "toggle", "1", false),
                   setting("anisotropy", "Graphics", QT_TR_NOOP("Texture filtering"), QT_TR_NOOP("Sharper textures at a glancing angle."), "choice",
                           "0", true, {option("0", QT_TR_NOOP("As the game asks")), option("1", QT_TR_NOOP("Off")), option("2", "2×"), option("4", "4×"), option("8", "8×"), option("16", "16×")}),
                   setting("shadows", "Graphics", QT_TR_NOOP("Shadows"), QT_TR_NOOP("Toggle shadow maps and shadow post-processing in the engine."), "toggle", "1", true),
                   setting("bloom", "Graphics", QT_TR_NOOP("Bloom"), QT_TR_NOOP("Bright lights glow."), "toggle", "1", true),
                   setting("depth_of_field", "Graphics", QT_TR_NOOP("Depth of field"), QT_TR_NOOP("The game's focus blur."), "toggle", "1", true),
                   setting("vignette", "Graphics", QT_TR_NOOP("Vignette"), QT_TR_NOOP("The game's vignette pass."), "toggle", "1", true),
                   setting("fog", "Graphics", QT_TR_NOOP("Fog"), QT_TR_NOOP("Depth and height fog."), "toggle", "1", true),
                   setting("lod_scale", "Graphics", QT_TR_NOOP("Model detail"), QT_TR_NOOP("Lower values make the game switch models to their simpler detail earlier, which lowers the vertex cost of a frame."), "choice", "1", true,
                           {option("1", QT_TR_NOOP("Game")), option("0.6", QT_TR_NOOP("Reduced")), option("0.35", QT_TR_NOOP("Low")), option("0.2", QT_TR_NOOP("Lowest"))}),
                   setting("anti_aliasing", "Graphics", QT_TR_NOOP("Anti-aliasing"), QT_TR_NOOP("The game's own shader anti-aliasing pass. Off takes the plain variant."), "toggle", "1", true),
                   setting("lens_flares", "Graphics", QT_TR_NOOP("Lens flares"), QT_TR_NOOP("The game's lens flare passes. Off turns both off in the engine."), "toggle", "1", true),
                   setting("shadow_map_scale", "Graphics", QT_TR_NOOP("Shadow map scale"),
                           QT_TR_NOOP("The engine's shadow map size. Lower values scale it down, which lowers the cost of the shadow passes."),
                           "choice", "1", true,
                           {option("1", QT_TR_NOOP("Game")), option("0.5", QT_TR_NOOP("Half")), option("0.25", QT_TR_NOOP("Quarter"))}),
                   setting("shadow_cascades", "Graphics", QT_TR_NOOP("Shadow cascades"),
                           QT_TR_NOOP("The most shadow cascades the engine draws. Fewer lower the cost of shadows."),
                           "choice", "0", true,
                           {option("0", QT_TR_NOOP("Game")), option("1", "1"), option("2", "2"), option("3", "3"), option("4", "4")}),
                   setting("field_env_effects", "Graphics", QT_TR_NOOP("Environment effects"),
                           QT_TR_NOOP("The field's environment effects. Off turns their passes off in the engine."), "toggle", "1", true),
                   setting("dynamic_resolution", "Graphics", QT_TR_NOOP("Dynamic resolution"), QT_TR_NOOP("Adjust scene quality to completed GPU work. Resolution is the maximum scale."), "toggle", "0", true),
                   setting("dynamic_resolution_min", "Graphics", QT_TR_NOOP("Minimum render scale"), QT_TR_NOOP("The lower limit for dynamic resolution."), "choice", "0.5", true,
                           {option("0.25", "0.25×"), option("0.5", "0.5×"), option("0.625", "0.625×"), option("0.75", "0.75×"), option("1", "1×")}),
                   setting("dynamic_resolution_fps", "Graphics", QT_TR_NOOP("Dynamic resolution target"), QT_TR_NOOP("GPU frame budget. Does not change the game's speed or frame-rate limit."), "choice", "60", true,
                           {option("30", "30 FPS"), option("60", "60 FPS"), option("90", "90 FPS"), option("120", "120 FPS")}),
                   setting("texture_lod_bias", "Graphics", QT_TR_NOOP("Texture detail"), QT_TR_NOOP("Coarser mipmaps reduce sampling detail. Texture allocations stay the same."), "choice", "0", true,
                           {option("0", QT_TR_NOOP("Game")), option("1", QT_TR_NOOP("Reduced")), option("2", QT_TR_NOOP("Low")), option("3", QT_TR_NOOP("Lowest"))}),
                   setting("presentation_filter", "Graphics", QT_TR_NOOP("Window scaling filter"), QT_TR_NOOP("Resizing the final image. The game upscales the scene separately."), "choice", "1", false,
                           {option("1", QT_TR_NOOP("Linear")), option("0", QT_TR_NOOP("Nearest"))})}),
            group(QT_TR_NOOP("Controls"), "controls", {
                setting("keyboard_mouse_enabled", "Keyboard and mouse", QT_TR_NOOP("Keyboard and mouse input"), QT_TR_NOOP("Controller activity takes priority. Keyboard and mouse resume after the controller is idle."), "toggle", "1", false),
                setting("native_mouse_camera", "Keyboard and mouse", QT_TR_NOOP("Experimental mouse camera"), QT_TR_NOOP("The mouse turns the camera directly, like a PC game, and the game's motion controls are not needed. Turn it off to use the regular mouse aim below, which works like motion controls."),
                        "toggle", "0", false),
                setting("mouselook_sensitivity", "Keyboard and mouse", QT_TR_NOOP("Camera sensitivity"),
                        QT_TR_NOOP("How far the experimental mouse camera turns horizontally."), "choice", "100", false,
                        {option("25", "25%"), option("50", "50%"), option("75", "75%"), option("100", "100%"),
                         option("125", "125%"), option("150", "150%"), option("200", "200%"),
                         option("300", "300%"), option("400", "400%"), option("600", "600%"),
                         option("800", "800%"), option("1000", "1000%")}),
                setting("mouselook_vertical_sensitivity", "Keyboard and mouse", QT_TR_NOOP("Camera vertical sensitivity"),
                        QT_TR_NOOP("The up and down turn of the experimental mouse camera, compared to the horizontal one."),
                        "choice", "100", false,
                        {option("50", "50%"), option("75", "75%"), option("100", QT_TR_NOOP("Same")), option("125", "125%"),
                         option("150", "150%"), option("200", "200%")}),
                setting("mouselook_screen_space", "Keyboard and mouse", QT_TR_NOOP("Screen-space camera turn"),
                        QT_TR_NOOP("The experimental mouse camera moves the same distance on screen on both axes. The horizontal "
                                   "turn is divided by the cosine of the vertical angle, up to three times at the steep ends."),
                        "toggle", "0", false),
                setting("gamepad_menu_layout", "Controllers", QT_TR_NOOP("Xbox/PlayStation layout in menus"), QT_TR_NOOP("Bottom button confirms in menus and activates visible A-button interaction prompts. Gameplay restores its own layout when the prompt disappears. Prompts keep Nintendo labels."), "toggle", "0", false)}),
            group(QT_TR_NOOP("Controller input"), "controls",
                  {setting("gamepad_deadzone", "Controllers", QT_TR_NOOP("Stick dead zone"), QT_TR_NOOP("Ignore small stick movements around the center."), "choice", "20", false,
                           {option("0", "0%"), option("5", "5%"), option("10", "10%"), option("15", "15%"), option("20", "20%"), option("25", "25%"), option("30", "30%"), option("40", "40%")}),
                   setting("gamepad_rumble", "Controllers", QT_TR_NOOP("Rumble"), QT_TR_NOOP("How strongly your controller vibrates when the game asks. Off turns it off."), "choice", "100",
                           false,
                           {option("0", QT_TR_NOOP("Off")), option("40", QT_TR_NOOP("Light")), option("70", QT_TR_NOOP("Medium")), option("100", QT_TR_NOOP("Full"))}),
                   setting("gamepad_swap_ab", "Controllers", QT_TR_NOOP("Swap A and B"),
                           QT_TR_NOOP("A and B trade places in play, for Xbox and PlayStation layouts."), "toggle", "0", false),
                   setting("gamepad_background", "Controllers", QT_TR_NOOP("Background input"),
                           QT_TR_NOOP("The controllers still play the game while its window is not focused."), "toggle", "0", false),
                   setting("gamepad_joycon_pair", "Controllers", QT_TR_NOOP("Pair Joy-Cons"),
                           QT_TR_NOOP("A left and right Joy-Con play together. Restart the game after changing this."),
                           "choice", "1", false, {option("0", QT_TR_NOOP("Separate")), option("1", QT_TR_NOOP("Together"))}),
                   setting("gamepad_map", "Controllers", QT_TR_NOOP("Controller buttons"), QT_TR_NOOP("Gameplay mappings. The optional menu layout swaps A/B and X/Y in menus."), "controller_map", "", false)}),
            group(QT_TR_NOOP("Keyboard and mouse"), "keyboard",
                  {setting("mouse_aim", "Keyboard and mouse", QT_TR_NOOP("Mouse aim"), QT_TR_NOOP("The regular way to aim with the mouse: click in the game's window and it aims the way motion controls do (turn the game's motion controls on). Left Alt lets the mouse go, and the game's menu does too. The experimental mouse camera replaces this while it is on."),
                           "toggle", "1", false),
                   setting("mouse_sensitivity", "Keyboard and mouse", QT_TR_NOOP("Mouse sensitivity"), QT_TR_NOOP("How far the mouse turns the aim. The game's own motion sensitivity applies on top."), "choice",
                           "100", false,
                           {option("25", "25%"), option("50", "50%"), option("75", "75%"), option("100", "100%"),
                            option("125", "125%"), option("150", "150%"), option("200", "200%"), option("300", "300%"),
                            option("400", "400%"), option("600", "600%"), option("800", "800%"),
                            option("1000", "1000%")}),
                   setting("mouse_sensitivity_y", "Keyboard and mouse", QT_TR_NOOP("Vertical sensitivity"), QT_TR_NOOP("The up and down aim, compared to left and right."), "choice", "100", false,
                           {option("50", "50%"), option("75", "75%"), option("100", QT_TR_NOOP("Same")), option("125", "125%"),
                            option("150", "150%")}),
                   setting("mouse_invert_y", "Keyboard and mouse", QT_TR_NOOP("Invert vertical aim"), "", "toggle", "0", false),
                   setting("input_rate", "Keyboard and mouse", QT_TR_NOOP("Input rate"),
                           QT_TR_NOOP("How often the mouse and keyboard are collected between the display's passes. A higher "
                                      "rate lowers the mouse's latency, at a small CPU cost."),
                           "choice", "100", false,
                           {option("60", "60 Hz"), option("100", "100 Hz"), option("125", "125 Hz"),
                            option("144", "144 Hz"), option("240", "240 Hz")}),
                   key("ls_up", QT_TR_NOOP("Move forward"), "W"), key("ls_down", QT_TR_NOOP("Move back"), "S"), key("ls_left", QT_TR_NOOP("Move left"), "A"),
                   key("ls_right", QT_TR_NOOP("Move right"), "D"), key("zr", QT_TR_NOOP("Shoot (ZR)"), "Mouse Left"),
                   key("r", QT_TR_NOOP("Sub weapon (R)"), "Mouse Right"), key("zl", QT_TR_NOOP("Swim (ZL)"), "Left Shift"),
                   key("b", QT_TR_NOOP("Jump (B)"), "Space, Backspace"), key("r3", QT_TR_NOOP("Special weapon (R stick)"), "E"),
                   key("x", QT_TR_NOOP("Map (X)"), "Tab"), key("y", QT_TR_NOOP("Camera behind you (Y)"), "R"), key("a", "A", "F, Return"),
                   key("l", "L", "Q"), key("l3", QT_TR_NOOP("L stick click"), "C"), key("up", QT_TR_NOOP("This way! (D-pad up)"), "Up"),
                   key("down", QT_TR_NOOP("Booyah! (D-pad down)"), "Down"), key("left", QT_TR_NOOP("D-pad left"), "Left"),
                   key("right", QT_TR_NOOP("D-pad right"), "Right"), key("plus", "Plus", "P"), key("minus", "Minus", "M"),
                   key("rs_up", QT_TR_NOOP("Camera up"), "I"), key("rs_down", QT_TR_NOOP("Camera down"), "K"), key("rs_left", QT_TR_NOOP("Camera left"), "J"),
                   key("rs_right", QT_TR_NOOP("Camera right"), "L"), key("cursor", QT_TR_NOOP("Free the mouse"), "Left Alt")}),
            group(QT_TR_NOOP("Keys in menus"), "keyboard",
                  {setting("mouse_in_menus", "Keyboard and mouse", QT_TR_NOOP("Mouse in menus"), QT_TR_NOOP("The game's menus let the mouse go: point at a button and the menu's cursor goes there, click to pick it. The keys below are the menus' own while one is up."),
                           "toggle", "1", false),
                   menuKey("a", QT_TR_NOOP("Pick (A)"), "Return, Space, F"), menuKey("b", QT_TR_NOOP("Back (B)"), "Backspace, Mouse Right"),
                   menuKey("l", QT_TR_NOOP("Tab left (L)"), "Q"), menuKey("r", QT_TR_NOOP("Tab right (R)"), "E"), menuKey("x", "X", "X, Tab"),
                   menuKey("y", "Y", "Y"), menuKey("zl", "ZL", "Z"), menuKey("zr", "ZR", "C"),
                   menuKey("up", "Up", "Up, W"), menuKey("down", "Down", "Down, S"), menuKey("left", "Left", "Left, A"),
                   menuKey("right", "Right", "Right, D"), menuKey("plus", "Plus", "P"), menuKey("minus", "Minus", "M"),
                   menuKey("l3", QT_TR_NOOP("L stick click"), "Left Shift"), menuKey("r3", QT_TR_NOOP("R stick click"), "Left Ctrl"),
                   menuKey("rs_up", QT_TR_NOOP("Right stick up"), "I"), menuKey("rs_down", QT_TR_NOOP("Right stick down"), "K"),
                   menuKey("rs_left", QT_TR_NOOP("Right stick left"), "J"), menuKey("rs_right", QT_TR_NOOP("Right stick right"), "L")}),
            group(QT_TR_NOOP("LAN play"), "network",
                  {setting("network", "Network", QT_TR_NOOP("Network"), QT_TR_NOOP("Lets the game use your connection. LAN play and online play need it."),
                           "toggle", "0", false),
                   setting("lan_adapter", "Network", QT_TR_NOOP("LAN adapter"), QT_TR_NOOP("Where the game looks for LAN and local-play lobbies. Pick ZeroTier's adapter to play with friends on your ZeroTier network as if you were on one LAN."),
                           "adapter", "", false)}),
            group(QT_TR_NOOP("Shaders"), "shaders",
                  {setting("async_pipelines", "Performance", QT_TR_NOOP("Compile shaders in the background"), QT_TR_NOOP("No pause when something new appears: it shows up a few frames late instead."), "toggle", "0", false),
                   setting("pipeline_libraries", "Performance", QT_TR_NOOP("Pipeline libraries"), QT_TR_NOOP("Links the parts of a pipeline that compile once. Off makes each pipeline compile its shaders whole."),
                           "toggle", "1", true),
                   setting("pipeline_optimize", "Performance", QT_TR_NOOP("Pipeline optimization"),
                           QT_TR_NOOP("A pipeline linked from libraries is optimized in the background, for faster GPU drawing. "
                                      "Off keeps the fast link and skips the second compile, at some drawing speed."),
                           "toggle", "1", true),
                   setting("pipeline_warm", "Performance", QT_TR_NOOP("Pipeline warming"),
                           QT_TR_NOOP("Shaders found during preparation are compiled into the driver's cache before a draw "
                                      "asks for them. All parts is a long first compile that later runs take from the cache."),
                           "choice", "1", true,
                           {option("0", QT_TR_NOOP("Off")), option("1", QT_TR_NOOP("Large parts only")), option("2", QT_TR_NOOP("All parts"))}),
                   setting("pipeline_threads", "Performance", QT_TR_NOOP("Pipeline threads"),
                           QT_TR_NOOP("The threads that make new pipelines while the game goes on. Auto uses all but two, at "
                                      "low priority past the first two."), "choice", "0", false,
                           {option("0", QT_TR_NOOP("Auto")), option("2", "2"), option("4", "4"), option("8", "8"),
                            option("16", "16"), option("32", "32")}),
                   setting("quick_pipelines", "Performance", QT_TR_NOOP("Quick first draws"), QT_TR_NOOP("Compiles a quick pipeline for a new draw and replaces it with an optimized one in the background. Needs Pipeline libraries off."), "toggle", "0", true),
                   setting("prepare_shaders", "Performance", QT_TR_NOOP("Shaders of earlier runs"), QT_TR_NOOP("Made before the game starts for no stutter, or while it plays to start sooner."), "choice", "2", true,
                           {option("2", QT_TR_NOOP("Before starting")), option("1", QT_TR_NOOP("While playing")), option("0", QT_TR_NOOP("Off"))}),
                   setting("startup_pipeline_seed", "Performance", QT_TR_NOOP("Startup shader seed"), QT_TR_NOOP("Uses the prepared pipeline seed in the game's data folder when no shader cache exists yet. Works with Shaders of earlier runs set to Before starting."), "toggle", "1", true),
                   setting("precise_float", "Performance", QT_TR_NOOP("Shader math"), QT_TR_NOOP("Fast lets the driver optimize the game's shaders. Exact rounds as the Switch does."), "choice",
                           "2", false,
                           {option("2", QT_TR_NOOP("Fast (recommended)")), option("1", QT_TR_NOOP("Exact")), option("0", QT_TR_NOOP("Fast everywhere"))}),
                   setting("frame_pacing", "Performance", QT_TR_NOOP("Frame pacing"),
                           QT_TR_NOOP("With VSync on: the game's next frame can also wait until the frame before is on the "
                                      "display, so frames don't queue for it. A display whose refresh is no whole fraction of "
                                      "the game's frame is never waited for."),
                           "choice", "1", false,
                           {option("0", QT_TR_NOOP("Timer")), option("1", QT_TR_NOOP("Display (recommended)")), option("2", QT_TR_NOOP("Display and hold"))}),
                   setting("memory_gb", "Performance", QT_TR_NOOP("Memory"),
                           QT_TR_NOOP("The memory the game sees. A game that runs out on the console's amount needs more."),
                           "choice", "0", true,
                           {option("0", QT_TR_NOOP("Console's (3.2 GB)")), option("6", QT_TR_NOOP("6 GB (4.8 GB)")), option("8", QT_TR_NOOP("8 GB (6.8 GB)")),
                            option("10", QT_TR_NOOP("10 GB (8 GB)")), option("12", QT_TR_NOOP("12 GB (experimental)"))}),
                   setting("vulkan_video", "Graphics", QT_TR_NOOP("Vulkan Video decode"),
                           QT_TR_NOOP("H.264 movies decode on the GPU where the driver has Vulkan Video. Experimental."),
                           "toggle", "0", true)}),
        };
    }();
    return groups;
}
} // namespace

GameSettings::GameSettings(QObject* parent) : QObject(parent) {}

void GameSettings::setPath(const QString& path) {
    path_ = path;
    reload();
}
QVariantList GameSettings::groups() const {
    QVariantList out;
    for (const QVariant& g : catalog()) {
        QVariantMap group = g.toMap();
        QVariantList shown;
        for (const QVariant& s : group.value("settings").toList())
            if (appliesTo(s.toMap().value("key").toString())) shown.append(s);
        if (shown.isEmpty()) continue;
        group.insert("settings", shown);
        out.append(group);
    }
    return out;
}

void GameSettings::setGame(const QString& game) {
    if (game == game_) return;
    game_ = game;
    revision_++;
    emit changed();
}

/// The graphics options that act through the 0100 executable's own hooks alone (its LOD bind and vignette
/// binder have no twin in Raiders, and the framerate hooks drive smooth motion and dynamic resolution
/// there) do nothing in Raiders, so its page doesn't list them. Every other setting is the runtime's or
/// works through both executables' hooks, for any game
bool GameSettings::appliesTo(const QString& key) const {
    static const QSet<QString> splatoonOnly = {
        "adapt_aspect", "vignette", "smooth_motion", "lod_scale",
        "dynamic_resolution", "dynamic_resolution_min", "dynamic_resolution_fps"};
    return game_ != QLatin1String("raiders") || !splatoonOnly.contains(key);
}
bool GameSettings::exists() const { return QFileInfo::exists(path_); }

QVariantMap GameSettings::def(const QString& key) const {
    for (const QVariant& g : catalog())
        for (const QVariant& s : g.toMap().value("settings").toList())
            if (s.toMap().value("key").toString() == key) return s.toMap();
    return {};
}

QString GameSettings::value(const QString& key) const {
    bool found = false;
    QString v = file_.value(key, &found);
    return found ? v : def(key).value("default").toString();
}

void GameSettings::save() {
    QString why;
    error_ = file_.save(path_, &why) ? QString() : tr("Couldn't save the settings: %1").arg(why);
    revision_++;
    emit changed();
}

void GameSettings::set(const QString& key, const QString& value) {
    if (key == "offline_player_name" && value.toUtf8().size() > 32) {
        error_ = tr("The offline player name must fit in 32 UTF-8 bytes.");
        emit changed();
        return;
    }
    if (this->value(key) == value) return;
    file_.set(key, value, def(key).value("section").toString());
    if (key == "smooth_motion" && value == "0")
        file_.set("fps_limit", "game", "Performance");
    save();
}

void GameSettings::setRaw(const QString& key, const QString& value, const QString& section) {
    bool found = false;
    if (file_.value(key, &found) == value && found) return;
    file_.set(key, value, section);
    save();
}

QString GameSettings::label(const QString& key) const {
    QVariantMap d = def(key);
    QString v = value(key), kind = d.value("kind").toString();
    // English, as the table has it: QML shows it through qsTr
    if (kind == "toggle") return v == "0" ? QStringLiteral(QT_TR_NOOP("Off")) : QStringLiteral(QT_TR_NOOP("On"));
    const QVariantList options = kind == "adapter" ? adapters() : d.value("options").toList();
    for (const QVariant& o : options)
        if (o.toMap().value("value").toString() == v) return o.toMap().value("label").toString();
    return v;
}

/// The runtime finds the adapter by the same name (lan_adapter, net_iface.c): Windows' friendly names
/// ("ZeroTier One [8056c2e21c000001]", "Ethernet"), Linux's (zt..., eth0)
QString GameSettings::keyName(int key, quint32 nativeScanCode, int modifiers) const {
    return sdlKeyName(key, nativeScanCode, Qt::KeyboardModifiers(modifiers));
}

QVariantList GameSettings::adapters() const {
    QVariantList out{option("", tr("Automatic (the one the internet goes through)")),
                     option("virtual", tr("Virtual LAN when connected (ZeroTier, Hamachi, Radmin)"))};
    for (const QNetworkInterface& i : QNetworkInterface::allInterfaces()) {
        if (!(i.flags() & QNetworkInterface::IsUp) || (i.flags() & QNetworkInterface::IsLoopBack)) continue;
        QString address;
        for (const QNetworkAddressEntry& e : i.addressEntries())
            if (e.ip().protocol() == QAbstractSocket::IPv4Protocol) address = e.ip().toString();
        if (address.isEmpty()) continue;
        QString name = i.humanReadableName(), lower = name.toLower();
        bool virtualLan = lower.contains("zerotier") || lower.contains("hamachi") || lower.contains("radmin") ||
                          lower.startsWith("zt") || lower.startsWith("feth") || lower.startsWith("ham");
        QString label = virtualLan ? tr("%1, %2 (virtual LAN)")
                        : i.type() == QNetworkInterface::Wifi ? QStringLiteral("%1, %2 (Wi-Fi)")
                        : i.type() == QNetworkInterface::Ethernet ? QStringLiteral("%1, %2 (Ethernet)")
                                                                  : QStringLiteral("%1, %2");
        out.append(option(name, label.arg(name, address)));
    }
    out.append(option("all", tr("Every adapter (experimental)")));

    return out;
}

void GameSettings::reload() {
    file_ = IniFile::load(path_);
    revision_++;
    emit changed();
}

void GameSettings::resetAll() {
    for (const QVariant& g : catalog())
        for (const QVariant& s : g.toMap().value("settings").toList()) {
            QVariantMap m = s.toMap();
            if (m.value("key") == "network") continue; // online play's, which Online turns on and off
            if (!appliesTo(m.value("key").toString())) continue; // another game's: this game's file keeps its own
            file_.set(m.value("key").toString(), m.value("default").toString(), m.value("section").toString());
        }
    save();
}

void GameSettings::applyGraphicsPreset(const QString& name) {
    if (name != "Performance" && name != "Balanced" && name != "Quality") return;
    const bool fast = name == "Performance", high = name == "Quality";
    const QMap<QString, QString> values = {
        {"resolution", fast ? "0.75" : high ? "1.5" : "1"},
        {"dynamic_resolution", high ? "0" : "1"}, {"dynamic_resolution_min", fast ? "0.5" : "0.625"},
        {"dynamic_resolution_fps", "60"}, {"shadows", fast ? "0" : "1"}, {"bloom", fast ? "0" : "1"},
        {"lod_scale", fast ? "0.35" : high ? "1" : "0.6"},
        {"anti_aliasing", fast ? "0" : "1"},
        {"lens_flares", fast ? "0" : "1"}, {"shadow_map_scale", fast ? "0.5" : "1"},
        {"shadow_cascades", fast ? "2" : "0"}, {"field_env_effects", fast ? "0" : "1"},
        {"depth_of_field", high ? "1" : "0"}, {"vignette", fast ? "0" : "1"}, {"fog", "1"},
        {"anisotropy", fast ? "1" : high ? "16" : "4"}, {"texture_lod_bias", fast ? "1" : "0"},
        {"presentation_filter", "1"}, {"smooth_motion", "0"}, {"fps_limit", "game"}, {"vsync", "1"}
    };
    for (auto it = values.cbegin(); it != values.cend(); ++it)
        if (appliesTo(it.key())) file_.set(it.key(), it.value(), def(it.key()).value("section").toString());
    save();
}

QString GameSettings::controllerValue(const QString& control) const {
    const QStringList keys = QStringLiteral("south east west north lb rb lt rt ls rs back start up down left right").split(' ');
    const QStringList defaults = QStringLiteral("B A Y X L R ZL ZR L3 R3 Minus Plus Up Down Left Right").split(' ');
    for (const auto& token : value("gamepad_map").simplified().split(' ', Qt::SkipEmptyParts))
        if (token.section(':', 0, 0).compare(control, Qt::CaseInsensitive) == 0) return token.section(':', 1);
    const int i = keys.indexOf(control);
    return i < 0 ? QStringLiteral("None") : defaults[i];
}
void GameSettings::setControllerMapping(const QString& control, const QString& target) {
    const QStringList keys = QStringLiteral("south east west north lb rb lt rt ls rs back start up down left right").split(' ');
    const QStringList buttons = QStringLiteral("A B X Y L R ZL ZR Plus Minus L3 R3 Up Down Left Right None").split(' ');
    if (!keys.contains(control) || !buttons.contains(target)) return;
    QStringList tokens;
    for (const auto& token : value("gamepad_map").simplified().split(' ', Qt::SkipEmptyParts))
        if (token.section(':', 0, 0).compare(control, Qt::CaseInsensitive) != 0) tokens.append(token);
    tokens.append(control + ':' + target);
    set("gamepad_map", tokens.join(' '));
}
