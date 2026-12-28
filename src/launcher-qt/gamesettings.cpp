// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "gamesettings.h"
#include "game.h"
#include "keynames.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QNetworkAddressEntry>
#include <QNetworkInterface>

namespace {
struct Option { const char* value; const char* label; bool translate; };
struct Entry {
    const char* key;
    const char* section;
    const char* title;
    const char* detail;
    const char* kind;
    const char* fallback;
    QList<Option> options;
    int minVal = 0;
    int maxVal = 100;
    int stepVal = 1;
    const char* unit = "";
};

struct KbmControlDef {
    const char* id;
    const char* label;
    const char* shortBadge;
    const char* category;
    const char* colorKey;
    const char* defaultPlay;
    const char* defaultMenu;
};

Option opt(const char* v, const char* l, bool tr = true) { return {v, l, tr}; }

QString trText(const char* text) {
    if (!text || !*text) return {};
    return QCoreApplication::translate("GameSettings", text);
}

const QList<KbmControlDef>& kbmCatalog() {
    static const QList<KbmControlDef> kList = {
        // Combat / Triggers (lime)
        {"zr",     QT_TR_NOOP("Shoot / Primary (ZR)"),     "ZR",   "combat", "lime",    "Mouse Left",        "None"},
        {"zl",     QT_TR_NOOP("Swim / Squid (ZL)"),        "ZL",   "combat", "lime",    "Left Shift",        "None"},
        {"r",      QT_TR_NOOP("Sub Weapon (R)"),           "R",    "combat", "lime",    "Mouse Right",       "E"},
        {"l",      QT_TR_NOOP("L Button / Prev Tab (L)"),  "L",    "combat", "lime",    "L",                 "Q"},
        {"r3",     QT_TR_NOOP("Special Weapon (R3)"),      "R3",   "combat", "lime",    "Q,E",               "None"},
        // Face buttons (magenta)
        {"a",      QT_TR_NOOP("Confirm / Interact (A)"),   "A",    "face",   "magenta", "Return,F",          "Return,Space,F"},
        {"b",      QT_TR_NOOP("Jump / Back (B)"),          "B",    "face",   "magenta", "Space,Mouse X1",    "Backspace,Mouse Right"},
        {"x",      QT_TR_NOOP("Map / Menu (X)"),           "X",    "face",   "magenta", "M,Tab",             "M,Tab"},
        {"y",      QT_TR_NOOP("Reset Camera (Y)"),         "Y",    "face",   "magenta", "Y,C",               "Y"},
        // Movement & Camera (purple)
        {"ls_up",    QT_TR_NOOP("Move Forward (LS ↑)"),    "L↑",   "move",   "purple",  "W",                 "W"},
        {"ls_down",  QT_TR_NOOP("Move Back (LS ↓)"),       "L↓",   "move",   "purple",  "S",                 "S"},
        {"ls_left",  QT_TR_NOOP("Move Left (LS ←)"),       "L←",   "move",   "purple",  "A",                 "A"},
        {"ls_right", QT_TR_NOOP("Move Right (LS →)"),      "L→",   "move",   "purple",  "D",                 "D"},
        {"l3",       QT_TR_NOOP("Left Stick Click (L3)"),  "L3",   "move",   "purple",  "Left Ctrl",         "None"},
        {"rs_up",    QT_TR_NOOP("Look Up (RS ↑)"),         "R↑",   "move",   "purple",  "I",                 "None"},
        {"rs_down",  QT_TR_NOOP("Look Down (RS ↓)"),       "R↓",   "move",   "purple",  "K",                 "None"},
        {"rs_left",  QT_TR_NOOP("Look Left (RS ←)"),       "R←",   "move",   "purple",  "J",                 "None"},
        {"rs_right", QT_TR_NOOP("Look Right (RS →)"),      "R→",   "move",   "purple",  "O",                 "None"},
        // D-Pad & System (orange)
        {"up",     QT_TR_NOOP("D-Pad Up / This Way"),      "D↑",   "system", "orange",  "Up,1",              "Up"},
        {"down",   QT_TR_NOOP("D-Pad Down / Booyah"),      "D↓",   "system", "orange",  "Down,2",            "Down"},
        {"left",   QT_TR_NOOP("D-Pad Left"),               "D←",   "system", "orange",  "Left,3",            "Left"},
        {"right",  QT_TR_NOOP("D-Pad Right"),              "D→",   "system", "orange",  "Right,4",           "Right"},
        {"plus",   QT_TR_NOOP("Equip / Pause (+)"),        "+",    "system", "orange",  "G,=",               "G"},
        {"minus",  QT_TR_NOOP("Rules / Minus (-)"),        "-",    "system", "orange",  "H,-",               "H"},
        {"cursor", QT_TR_NOOP("Toggle Mouse Capture"),     "LOCK", "system", "orange",  "Left Alt",          "Left Alt"},
    };
    return kList;
}

const KbmControlDef* findKbmControl(const QString& id) {
    for (const auto& c : kbmCatalog()) {
        if (QString::fromLatin1(c.id) == id) return &c;
    }
    return nullptr;
}

const QList<QPair<const char*, QList<Entry>>>& catalog() {
    static const QList<QPair<const char*, QList<Entry>>> kCatalog = {
        {QT_TR_NOOP("Profile"), {
            {"nickname", "Player", QT_TR_NOOP("Nickname"),
             QT_TR_NOOP("Shown in-game for your local player profile."), "text", "Player", {}},
            {"language", "Player", QT_TR_NOOP("Language"),
             QT_TR_NOOP("Game and launcher language."), "choice", "en-US", {
                opt("en-US", "English (US)", false), opt("en-GB", "English (UK)", false),
                opt("ja", "日本語", false), opt("fr", "Français", false),
                opt("fr-CA", "Français (Canada)", false), opt("de", "Deutsch", false),
                opt("es", "Español", false), opt("es-419", "Español (Latinoamérica)", false),
                opt("it", "Italiano", false), opt("nl", "Nederlands", false),
                opt("ru", "Русский", false), opt("ko", "한국어", false),
                opt("zh-Hans", "简体中文", false), opt("zh-Hant", "繁體中文", false),
                opt("pt-BR", "Português (Brasil)", false),
            }},
        }},
        {QT_TR_NOOP("Display"), {
            {"operation_mode", "Display", QT_TR_NOOP("Console mode"),
             QT_TR_NOOP("Docked (1080p target) or handheld mode."), "choice", "1", {
                opt("1", QT_TR_NOOP("Docked")), opt("0", QT_TR_NOOP("Handheld")),
            }},
            {"tv_resolution", "Display", QT_TR_NOOP("TV mode picture"),
             QT_TR_NOOP("Initial window resolution in docked mode."), "choice", "1080p", {
                opt("720p", "720p (1280×720)", false),
                opt("1080p", "1080p (1920×1080)", false),
                opt("1440p", "1440p (2560×1440)", false),
                opt("2160p", "4K (3840×2160)", false),
            }},
            {"fullscreen", "Display", QT_TR_NOOP("Fullscreen"),
             QT_TR_NOOP("Start the game in fullscreen mode (press F11 or Alt+Enter to toggle in-game)."), "toggle", "0", {}},
            {"aspect_mode", "Display", QT_TR_NOOP("Aspect ratio"),
             QT_TR_NOOP("Adapt 3D rendering to the window or ultrawide monitor while keeping in-game UI at 16:9."), "choice", "dynamic", {
                opt("dynamic", QT_TR_NOOP("Dynamic (match window)")),
                opt("16:9", QT_TR_NOOP("16:9 (letterbox)")),
                opt("stretch", QT_TR_NOOP("Stretch to window")),
            }},
            {"vsync", "Display", QT_TR_NOOP("VSync"),
             QT_TR_NOOP("Synchronize frames with your display to prevent screen tearing."), "toggle", "1", {}},
            {"presentation_filter", "Display", QT_TR_NOOP("Scaling filter"),
             QT_TR_NOOP("How the rendered frame is filtered when scaled to the window."), "choice", "1", {
                opt("1", QT_TR_NOOP("Linear (smooth)")),
                opt("0", QT_TR_NOOP("Nearest (sharp)")),
            }},
            {"perf_overlay", "Display", QT_TR_NOOP("Performance overlay"),
             QT_TR_NOOP("Show live FPS, frame-time graph, and GPU/CPU timings on screen (press F3 to toggle in-game)."), "toggle", "0", {}},
        }},
        {QT_TR_NOOP("Controls"), {
            {"keyboard_mouse_enabled", "Keyboard and mouse", QT_TR_NOOP("Keyboard and mouse"),
             QT_TR_NOOP("Play with keyboard and mouse. Automatically hands off to a controller when you move a stick or press a button."), "toggle", "1", {}},
            {"native_mouse_camera", "Keyboard and mouse", QT_TR_NOOP("Native mouse camera"),
             QT_TR_NOOP("Direct 1:1 mouse camera control with view-basis & spawn pitch matching (debug-mouse-cam). Recommended for crisp mouse aiming."), "toggle", "1", {}},
            {"mouse_aim", "Keyboard and mouse", QT_TR_NOOP("Mouse gyro aim"),
             QT_TR_NOOP("Emulate Switch motion controls with the mouse when Native mouse camera is off."), "toggle", "1", {}},
            {"mouselook_sensitivity", "Keyboard and mouse", QT_TR_NOOP("Native camera sensitivity"),
             QT_TR_NOOP("Horizontal mouse turn speed for Native mouse camera."), "slider", "100", {}, 10, 300, 5, "%"},
            {"mouselook_vertical_sensitivity", "Keyboard and mouse", QT_TR_NOOP("Native camera vertical sensitivity"),
             QT_TR_NOOP("Vertical pitch multiplier for Native mouse camera."), "slider", "100", {}, 10, 300, 5, "%"},
            {"mouse_sensitivity", "Keyboard and mouse", QT_TR_NOOP("Gyro mouse sensitivity"),
             QT_TR_NOOP("Mouse sensitivity when using gyro aim mode."), "slider", "100", {}, 10, 300, 5, "%"},
            {"mouse_sensitivity_y", "Keyboard and mouse", QT_TR_NOOP("Gyro vertical sensitivity"),
             QT_TR_NOOP("Vertical sensitivity multiplier for gyro aim mode."), "slider", "100", {}, 10, 300, 5, "%"},
            {"mouse_invert_y", "Keyboard and mouse", QT_TR_NOOP("Invert mouse Y"),
             QT_TR_NOOP("Invert vertical mouse movement for both camera modes."), "toggle", "0", {}},
            {"mouse_in_menus", "Keyboard and mouse", QT_TR_NOOP("Mouse in menus"),
             QT_TR_NOOP("Release the cursor in Splatoon 3 menus so you can hover and click buttons directly."), "toggle", "1", {}},
            {"gamepad_deadzone", "Controller", QT_TR_NOOP("Controller stick deadzone"),
             QT_TR_NOOP("Radial deadzone for gamepad analog sticks."), "slider", "20", {}, 0, 40, 1, "%"},
            {"gamepad_swap_ab", "Controller", QT_TR_NOOP("Swap A and B"),
             QT_TR_NOOP("Swap A and B on controllers (Xbox / PlayStation bottom-button confirm layout)."), "toggle", "0", {}},
            {"gyro_invert_x", "Controller", QT_TR_NOOP("Invert gyro horizontal"),
             QT_TR_NOOP("Turn the controller's gyro aim the other way left and right. Mouse gyro aim is not affected."), "toggle", "0", {}},
            {"gyro_invert_y", "Controller", QT_TR_NOOP("Invert gyro vertical"),
             QT_TR_NOOP("Turn the controller's gyro aim the other way up and down. Mouse gyro aim is not affected."), "toggle", "0", {}},
            {"icon_pack_follow", "Controller", QT_TR_NOOP("Automatic button icons"),
             QT_TR_NOOP("Automatically switch in-game HUD icons between Nintendo, PS5, Xbox, and Keyboard based on the active input device."), "toggle", "1", {}},
            {"icon_pack", "Controller", QT_TR_NOOP("Button icons"),
             QT_TR_NOOP("Built-in HUD button icon style (applies immediately while the game is running)."), "choice", "0", {
                opt("0", QT_TR_NOOP("Nintendo Switch")),
                opt("1", QT_TR_NOOP("PlayStation (PS5)")),
                opt("2", QT_TR_NOOP("Xbox")),
                opt("3", QT_TR_NOOP("Keyboard & Mouse")),
            }},
            {"icon_pack_custom", "Controller", QT_TR_NOOP("Custom icon pack"),
             QT_TR_NOOP("Load an icon pack folder from <workDir>/icon-packs/<name>/pack.txt. Applies live without restarting."), "iconpack", "", {}},
        }},
        {QT_TR_NOOP("Graphics"), {
            {"fps_limit", "Performance", QT_TR_NOOP("Frame rate"),
             QT_TR_NOOP("Target presentation rate for the Vulkan swapchain."), "choice", "60", {
                opt("60", "60 FPS", false), opt("0", QT_TR_NOOP("Unlocked")),
            }},
            {"shadows", "Graphics", QT_TR_NOOP("Shadows"),
             QT_TR_NOOP("Toggle shadow maps and shadow post-processing in the engine."), "toggle", "1", {}},
            {"shadow_map_scale", "Graphics", QT_TR_NOOP("Shadow map scale"),
             QT_TR_NOOP("The engine's shadow map size. Lower values scale it down, which lowers the cost of the shadow passes."), "choice", "1", {
                opt("0.5", "0.5×", false), opt("0.75", "0.75×", false),
                opt("1", QT_TR_NOOP("Default")), opt("1.5", "1.5×", false), opt("2", "2×", false),
            }},
            {"shadow_cascades", "Graphics", QT_TR_NOOP("Shadow cascades"),
             QT_TR_NOOP("The most shadow cascades the engine draws. Fewer lower the cost of shadows."), "choice", "0", {
                opt("0", QT_TR_NOOP("Default")), opt("1", "1", false),
                opt("2", "2", false), opt("3", "3", false), opt("4", "4", false),
            }},
            {"bloom", "Graphics", QT_TR_NOOP("Bloom"),
             QT_TR_NOOP("Bright lights glow."), "toggle", "1", {}},
            {"anti_aliasing", "Graphics", QT_TR_NOOP("Anti-aliasing"),
             QT_TR_NOOP("Smooths jagged edges in the 3D scene."), "toggle", "1", {}},
            {"depth_of_field", "Graphics", QT_TR_NOOP("Depth of field"),
             QT_TR_NOOP("Blurs distant backgrounds and cutscenes."), "toggle", "1", {}},
            {"lens_flares", "Graphics", QT_TR_NOOP("Lens flares"),
             QT_TR_NOOP("Bright light glare and flares."), "toggle", "1", {}},
            {"field_env_effects", "Graphics", QT_TR_NOOP("Environment effects"),
             QT_TR_NOOP("Ambient stage particles and atmospheric effects."), "toggle", "1", {}},
            {"vignette", "Graphics", QT_TR_NOOP("Vignette"),
             QT_TR_NOOP("Subtle darkening at the edges of the screen."), "toggle", "1", {}},
            {"fog", "Graphics", QT_TR_NOOP("Fog"),
             QT_TR_NOOP("Depth and height fog across stages."), "toggle", "1", {}},
            {"lod_scale", "Graphics", QT_TR_NOOP("Model detail"),
             QT_TR_NOOP("Distance at which models switch to lower detail."), "choice", "1", {
                opt("0.35", QT_TR_NOOP("Low")), opt("0.6", QT_TR_NOOP("Medium")),
                opt("1", QT_TR_NOOP("Default")), opt("1.5", QT_TR_NOOP("High")),
            }},
            {"anisotropy", "Graphics", QT_TR_NOOP("Anisotropic filtering"),
             QT_TR_NOOP("Sharpens textures viewed at steep angles."), "choice", "0", {
                opt("0", QT_TR_NOOP("Default")), opt("1", QT_TR_NOOP("Off")),
                opt("4", "4×", false), opt("8", "8×", false), opt("16", "16×", false),
            }},
            {"texture_lod_bias", "Graphics", QT_TR_NOOP("Texture detail bias"),
             QT_TR_NOOP("Shifts texture mipmap selection. Negative is sharper; positive saves bandwidth."), "choice", "0", {
                opt("-1", "-1", false), opt("0", QT_TR_NOOP("Default")),
                opt("0.5", "+0.5", false), opt("1", "+1", false), opt("2", "+2", false),
            }},
        }},
        {QT_TR_NOOP("LAN play"), {
            {"network", "Network", QT_TR_NOOP("Network"),
             QT_TR_NOOP("Lets the game use your connection. LAN play and online play need it."), "toggle", "0", {}},
            {"lan_adapter", "Network", QT_TR_NOOP("LAN adapter"),
             QT_TR_NOOP("Where the game looks for LAN and local-play lobbies. Pick ZeroTier's adapter to play with friends on your ZeroTier network as if you were on one LAN."),
             "adapter", "", {}},
        }},
        {QT_TR_NOOP("Shaders"), {
            {"async_pipelines", "Performance", QT_TR_NOOP("Compile shaders in the background"),
             QT_TR_NOOP("No pause when something new appears: it shows up a few frames late instead."), "toggle", "1", {}},
            {"pipeline_libraries", "Performance", QT_TR_NOOP("Pipeline libraries"),
             QT_TR_NOOP("Links the parts of a pipeline that compile once. Auto enables fast linking on NVIDIA GPUs."), "choice", "auto", {
                opt("auto", QT_TR_NOOP("Auto")),
                opt("1", QT_TR_NOOP("On")),
                opt("0", QT_TR_NOOP("Off")),
            }},
            {"pipeline_threads", "Performance", QT_TR_NOOP("Pipeline threads"),
             QT_TR_NOOP("The threads that make new pipelines while the game goes on."), "choice", "0", {
                opt("0", QT_TR_NOOP("Auto")), opt("2", "2", false),
                opt("4", "4", false), opt("8", "8", false), opt("16", "16", false),
            }},
        }},
    };
    return kCatalog;
}

QString iconPackWord(const QString& num) {
    if (num == "1") return QStringLiteral("ps5");
    if (num == "2") return QStringLiteral("xbox");
    if (num == "3") return QStringLiteral("keyboard");
    return QStringLiteral("switch");
}
} // namespace

GameSettings::GameSettings(QObject* parent) : QObject(parent) {}

void GameSettings::setPath(const QString& path) {
    if (path_ == path && loaded_) return;
    path_ = path;
    loaded_ = false;
    reload();
}

void GameSettings::put(const QString& key, const QString& val, const QString& section) {
    file_.set(key, val, Library::active() ? QString() : section); // a library reads and writes its keys without one
}

bool GameSettings::exists() const { return lastExists_; }

QVariantList GameSettings::groups() const {
    QVariantList out;
    for (const auto& [title, entries] : catalog()) {
        QVariantList list;
        for (const Entry& e : entries) {
            QVariantList opts;
            for (const Option& o : e.options) {
                opts.append(QVariantMap{
                    {"value", QString::fromLatin1(o.value)},
                    {"label", o.translate ? trText(o.label) : QString::fromUtf8(o.label)},
                });
            }
            list.append(QVariantMap{
                {"key", QString::fromLatin1(e.key)},
                {"section", QString::fromLatin1(e.section)},
                {"title", trText(e.title)},
                {"detail", trText(e.detail)},
                {"kind", QString::fromLatin1(e.kind)},
                {"fallback", QString::fromLatin1(e.fallback)},
                {"nextLaunch", true},
                {"options", opts},
                {"min", e.minVal},
                {"max", e.maxVal},
                {"step", e.stepVal},
                {"unit", QString::fromLatin1(e.unit)},
            });
        }
        out.append(QVariantMap{
            {"id", QString::fromLatin1(title)},
            {"title", trText(title)},
            {"settings", list},
        });
    }
    return out;
}

QVariantMap GameSettings::def(const QString& key) const {
    for (const auto& [_, entries] : catalog()) {
        for (const Entry& e : entries) {
            if (QString::fromLatin1(e.key) == key) {
                QVariantList opts;
                for (const Option& o : e.options) {
                    opts.append(QVariantMap{
                        {"value", QString::fromLatin1(o.value)},
                        {"label", o.translate ? trText(o.label) : QString::fromUtf8(o.label)},
                    });
                }
                return QVariantMap{
                    {"key", QString::fromLatin1(e.key)},
                    {"section", QString::fromLatin1(e.section)},
                    {"kind", QString::fromLatin1(e.kind)},
                    {"fallback", QString::fromLatin1(e.fallback)},
                    {"options", opts},
                    {"min", e.minVal},
                    {"max", e.maxVal},
                    {"step", e.stepVal},
                    {"unit", QString::fromLatin1(e.unit)},
                };
            }
        }
    }
    return {};
}

QString GameSettings::value(const QString& key) const {
    bool found = false;
    const QString v = file_.value(key, &found);
    if (found) {
        if (!v.isEmpty() || key == "lan_adapter" || key == "icon_pack_custom") return v;
    }
    return def(key).value("fallback").toString();
}

QString GameSettings::label(const QString& key) const {
    const QVariantMap d = def(key);
    const QString kind = d.value("kind").toString();
    const QString v = value(key);
    if (kind == "toggle") return v == "0" ? trText(QT_TR_NOOP("Off")) : trText(QT_TR_NOOP("On"));
    if (kind == "slider") return v + d.value("unit").toString();
    const QVariantList options = kind == "adapter" ? adapters()
                               : kind == "iconpack" ? iconPacks()
                               : d.value("options").toList();
    for (const QVariant& o : options) {
        const QVariantMap m = o.toMap();
        if (m.value("value").toString() == v) return m.value("label").toString();
    }
    return v;
}

QVariantList GameSettings::adapters() const {
    auto mkOpt = [](const QString& v, const QString& l) {
        return QVariantMap{{"value", v}, {"label", l}};
    };
    QVariantList out{
        mkOpt(QString(), tr("Automatic (the one the internet goes through)")),
        mkOpt(QStringLiteral("virtual"), tr("Virtual LAN when connected (ZeroTier, Hamachi, Radmin)")),
    };
    for (const QNetworkInterface& i : QNetworkInterface::allInterfaces()) {
        if (!(i.flags() & QNetworkInterface::IsUp) || (i.flags() & QNetworkInterface::IsLoopBack)) continue;
        QString address;
        for (const QNetworkAddressEntry& e : i.addressEntries()) {
            if (e.ip().protocol() == QAbstractSocket::IPv4Protocol) {
                address = e.ip().toString();
                break;
            }
        }
        if (address.isEmpty()) continue;
        const QString name = i.humanReadableName();
        const QString lower = name.toLower();
        const bool virtualLan = lower.contains("zerotier") || lower.contains("hamachi") || lower.contains("radmin") ||
                                lower.startsWith("zt") || lower.startsWith("feth") || lower.startsWith("ham");
        const QString label = virtualLan ? tr("%1, %2 (virtual LAN)")
                            : i.type() == QNetworkInterface::Wifi ? QStringLiteral("%1, %2 (Wi-Fi)")
                            : i.type() == QNetworkInterface::Ethernet ? QStringLiteral("%1, %2 (Ethernet)")
                                                                      : QStringLiteral("%1, %2");
        out.append(mkOpt(name, label.arg(name, address)));
    }
    out.append(mkOpt(QStringLiteral("all"), tr("Every adapter (experimental)")));
    return out;
}

QVariantList GameSettings::iconPacks() const {
    QVariantList out{
        QVariantMap{{"value", QString()}, {"label", tr("Built-in (automatic / selected above)")}},
    };
    QStringList dirs;
    if (!path_.isEmpty()) dirs << QFileInfo(path_).dir().filePath(QStringLiteral("icon-packs"));
    const QString bundled = Bundled::iconPacksDir();
    if (!bundled.isEmpty() && !dirs.contains(bundled)) dirs << bundled;

    QStringList seen;
    for (const QString& root : dirs) {
        const QDir dir(root);
        if (!dir.exists()) continue;
        const QStringList entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QString& name : entries) {
            if (seen.contains(name)) continue;
            if (QFileInfo(dir.filePath(name + QStringLiteral("/pack.txt"))).isFile()) {
                seen << name;
                out.append(QVariantMap{{"value", name}, {"label", name}});
            }
        }
    }
    return out;
}

QVariantList GameSettings::kbmControls() const {
    QVariantList out;
    for (const auto& c : kbmCatalog()) {
        out.append(QVariantMap{
            {"id", QString::fromLatin1(c.id)},
            {"label", trText(c.label)},
            {"shortBadge", QString::fromUtf8(c.shortBadge)},
            {"category", QString::fromLatin1(c.category)},
            {"colorKey", QString::fromLatin1(c.colorKey)},
            {"defaultPlay", QString::fromLatin1(c.defaultPlay)},
            {"defaultMenu", QString::fromLatin1(c.defaultMenu)},
        });
    }
    return out;
}

QString GameSettings::kbmBinding(const QString& controlId, bool menuLayer) const {
    const auto* c = findKbmControl(controlId);
    if (!c) return {};
    const QString key = (menuLayer ? QStringLiteral("menu_key_") : QStringLiteral("key_")) + controlId;
    bool found = false;
    const QString val = file_.value(key, &found);
    if (found && !val.trimmed().isEmpty()) return val.trimmed();
    return QString::fromLatin1(menuLayer ? c->defaultMenu : c->defaultPlay);
}

void GameSettings::setKbmBinding(const QString& controlId, bool menuLayer, const QString& value) {
    if (!findKbmControl(controlId)) return;
    const QString key = (menuLayer ? QStringLiteral("menu_key_") : QStringLiteral("key_")) + controlId;
    put(key, value.trimmed().isEmpty() ? QStringLiteral("None") : value.trimmed(),
              QStringLiteral("Keyboard and mouse"));
    save();
}

void GameSettings::resetKbmBindings(bool menuLayer) {
    for (const auto& c : kbmCatalog()) {
        const QString id = QString::fromLatin1(c.id);
        const QString key = (menuLayer ? QStringLiteral("menu_key_") : QStringLiteral("key_")) + id;
        const QString defVal = QString::fromLatin1(menuLayer ? c.defaultMenu : c.defaultPlay);
        put(key, defVal, QStringLiteral("Keyboard and mouse"));
    }
    save();
}

QString GameSettings::sdlKeyNameForEvent(int key, quint32 nativeScanCode, int modifiers) const {
    return sdlKeyName(key, nativeScanCode, static_cast<Qt::KeyboardModifiers>(modifiers));
}

void GameSettings::writeIconPackRequest(const QString& request) const {
    if (path_.isEmpty() || request.isEmpty()) return;
    const QFileInfo fi(path_);
    const QString reqPath = fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".icon-pack"));
    QFile f(reqPath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(request.toUtf8());
        f.write("\n");
    }
}

void GameSettings::applyGraphicsPreset(const QString& name) {
    if (name != "Performance" && name != "Balanced" && name != "Quality") return;
    const bool fast = (name == "Performance");
    const bool high = (name == "Quality");
    const QMap<QString, QString> values = {
        {"shadows", fast ? "0" : "1"},
        {"shadow_map_scale", fast ? "0.5" : "1"},
        {"shadow_cascades", fast ? "2" : "0"},
        {"bloom", fast ? "0" : "1"},
        {"anti_aliasing", fast ? "0" : "1"},
        {"depth_of_field", high ? "1" : "0"},
        {"lens_flares", fast ? "0" : "1"},
        {"field_env_effects", fast ? "0" : "1"},
        {"vignette", fast ? "0" : "1"},
        {"fog", "1"},
        {"lod_scale", fast ? "0.35" : (high ? "1" : "0.6")},
        {"anisotropy", fast ? "1" : (high ? "16" : "4")},
        {"texture_lod_bias", fast ? "1" : "0"},
        {"presentation_filter", "1"},
        {"fps_limit", "60"},
        {"vsync", "1"},
    };
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        const QVariantMap d = def(it.key());
        if (!d.isEmpty()) put(it.key(), it.value(), d.value("section").toString());
    }
    save();
}

void GameSettings::set(const QString& key, const QString& val) {
    const QVariantMap d = def(key);
    if (d.isEmpty()) return;
    put(key, val, d.value("section").toString());
    save();

    // Hot-swap in-game button icons when changed while the game is running.
    if (key == "icon_pack_follow") {
        writeIconPackRequest(val == "0" ? QStringLiteral("follow:0") : QStringLiteral("follow:1"));
    } else if (key == "icon_pack_custom") {
        const bool follow = value("icon_pack_follow") != "0";
        const QString prefix = follow ? QString() : QStringLiteral("force:");
        if (!val.isEmpty()) writeIconPackRequest(prefix + QStringLiteral("custom:") + val);
        else writeIconPackRequest(prefix + iconPackWord(value("icon_pack")));
    } else if (key == "icon_pack") {
        const bool follow = value("icon_pack_follow") != "0";
        const QString prefix = follow ? QString() : QStringLiteral("force:");
        writeIconPackRequest(prefix + iconPackWord(val));
    }
}

void GameSettings::setRaw(const QString& key, const QString& val, const QString& section) {
    put(key, val, section);
    save();
}

void GameSettings::reload() {
    const QFileInfo fi(path_);
    const bool nowExists = !path_.isEmpty() && fi.isFile();
    const qint64 nowMtime = nowExists ? fi.lastModified().toMSecsSinceEpoch() : 0;
    const qint64 nowSize = nowExists ? fi.size() : -1;
    if (loaded_ && nowExists == lastExists_ && nowMtime == lastMtimeMs_ && nowSize == lastSize_) return;

    loaded_ = true;
    lastExists_ = nowExists;
    lastMtimeMs_ = nowMtime;
    lastSize_ = nowSize;
    file_ = nowExists ? IniFile::load(path_) : IniFile{};
    error_.clear();
    ++revision_;
    emit changed();
}

void GameSettings::resetAll() {
    for (const auto& [_, entries] : catalog()) {
        for (const Entry& e : entries) {
            if (QString::fromLatin1(e.key) == "network") continue;
            put(QString::fromLatin1(e.key), QString::fromLatin1(e.fallback), QString::fromLatin1(e.section));
        }
    }
    for (const auto& c : kbmCatalog()) {
        const QString id = QString::fromLatin1(c.id);
        put(QStringLiteral("key_") + id, QString::fromLatin1(c.defaultPlay), QStringLiteral("Keyboard and mouse"));
        put(QStringLiteral("menu_key_") + id, QString::fromLatin1(c.defaultMenu), QStringLiteral("Keyboard and mouse"));
    }
    save();
}

void GameSettings::save() {
    if (path_.isEmpty()) return;
    error_.clear();
    if (!file_.save(path_, &error_) && error_.isEmpty()) error_ = tr("Couldn't save game settings.");
    const QFileInfo fi(path_);
    loaded_ = true;
    lastExists_ = fi.isFile();
    lastMtimeMs_ = lastExists_ ? fi.lastModified().toMSecsSinceEpoch() : 0;
    lastSize_ = lastExists_ ? fi.size() : -1;
    ++revision_;
    emit changed();
}
