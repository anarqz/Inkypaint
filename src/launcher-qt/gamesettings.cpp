// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "gamesettings.h"
#include <QFileInfo>

namespace {
struct Option { const char* value; const char* label; };
struct Entry {
    const char* key;
    const char* section;
    const char* title;
    const char* detail;
    const char* kind;
    const char* fallback;
    QList<Option> options;
};

const QList<QPair<QString, QList<Entry>>>& catalog() {
    static const QList<QPair<QString, QList<Entry>>> kCatalog = {
        {QStringLiteral("Game"), {
            {"nickname", "Player", "Nickname", "Shown in-game for your local player profile.", "text", "Player", {}},
            {"language", "Player", "Language", "Preferred in-game language (DM_LANG).", "choice", "en-US", {
                {"en-US", "English (US)"}, {"en-GB", "English (UK)"}, {"ja", "Japanese"},
                {"fr", "French"}, {"de", "German"}, {"es", "Spanish"},
                {"it", "Italian"}, {"nl", "Dutch"}, {"ko", "Korean"},
                {"zh-Hans", "Chinese (Simplified)"}, {"zh-Hant", "Chinese (Traditional)"}
            }},
            {"operation_mode", "Game", "Console mode", "Docked (1080p target) or handheld mode (DM_OPMODE).", "choice", "1", {
                {"1", "Docked"}, {"0", "Handheld"}
            }},
            {"fps_limit", "Game", "Frame rate cap", "Target presentation rate for the Vulkan swapchain (DM_PC_FPS).", "choice", "60", {
                {"60", "60 FPS"}, {"0", "Unlocked"}
            }},
            {"fullscreen", "Game", "Fullscreen", "Start the game in fullscreen mode (press F11 or Alt+Enter to toggle in-game).", "toggle", "0", {}},
            {"aspect_mode", "Game", "Aspect ratio", "Adapt 3D rendering to the window or ultrawide monitor while keeping in-game UI at 16:9 (DM_PC_ASPECT_MODE).", "choice", "dynamic", {
                {"dynamic", "Dynamic (match window)"},
                {"16:9", "16:9 (letterbox)"},
                {"stretch", "Stretch to window"}
            }},
            {"async_pipelines", "Game", "Async shader compilation", "Compile Vulkan graphics pipelines in the background to minimize stutter.", "toggle", "1", {}},
            {"perf_overlay", "Game", "Performance overlay", "Show live FPS, frame-time graph, and GPU/CPU timings on screen (press F3 to toggle in-game).", "toggle", "0", {}},
        }},
    };
    return kCatalog;
}
} // namespace

GameSettings::GameSettings(QObject* parent) : QObject(parent) {}

void GameSettings::setPath(const QString& path) {
    if (path_ == path && loaded_) return;
    path_ = path;
    loaded_ = false;
    reload();
}

bool GameSettings::exists() const { return lastExists_; }

QVariantList GameSettings::groups() const {
    static const QVariantList cached = [] {
        QVariantList out;
        for (const auto& [title, entries] : catalog()) {
            QVariantList list;
            for (const Entry& e : entries) {
                QVariantList opts;
                for (const Option& o : e.options) {
                    opts.append(QVariantMap{{"value", QString::fromLatin1(o.value)}, {"label", QString::fromLatin1(o.label)}});
                }
                list.append(QVariantMap{
                    {"key", QString::fromLatin1(e.key)},
                    {"section", QString::fromLatin1(e.section)},
                    {"title", QString::fromLatin1(e.title)},
                    {"detail", QString::fromLatin1(e.detail)},
                    {"kind", QString::fromLatin1(e.kind)},
                    {"fallback", QString::fromLatin1(e.fallback)},
                    {"nextLaunch", true},
                    {"options", opts},
                });
            }
            out.append(QVariantMap{{"title", title}, {"settings", list}});
        }
        return out;
    }();
    return cached;
}

QVariantMap GameSettings::def(const QString& key) const {
    for (const QVariant& g : groups()) {
        for (const QVariant& s : g.toMap().value("settings").toList()) {
            const QVariantMap m = s.toMap();
            if (m.value("key").toString() == key) return m;
        }
    }
    return {};
}

QString GameSettings::value(const QString& key) const {
    bool found = false;
    const QString v = file_.value(key, &found);
    if (found && !v.isEmpty()) return v;
    return def(key).value("fallback").toString();
}

QString GameSettings::label(const QString& key) const {
    const QString v = value(key);
    for (const QVariant& o : def(key).value("options").toList()) {
        const QVariantMap m = o.toMap();
        if (m.value("value").toString() == v) return m.value("label").toString();
    }
    return v;
}

void GameSettings::set(const QString& key, const QString& val) {
    const QVariantMap d = def(key);
    if (d.isEmpty()) return;
    file_.set(key, val, d.value("section").toString());
    save();
}

void GameSettings::setRaw(const QString& key, const QString& val, const QString& section) {
    file_.set(key, val, section);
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
            file_.set(QString::fromLatin1(e.key), QString::fromLatin1(e.fallback), QString::fromLatin1(e.section));
        }
    }
    save();
}

void GameSettings::save() {
    if (path_.isEmpty()) return;
    error_.clear();
    if (!file_.save(path_, &error_) && error_.isEmpty()) error_ = QStringLiteral("Couldn't save game settings.");
    const QFileInfo fi(path_);
    loaded_ = true;
    lastExists_ = fi.isFile();
    lastMtimeMs_ = lastExists_ ? fi.lastModified().toMSecsSinceEpoch() : 0;
    lastSize_ = lastExists_ ? fi.size() : -1;
    ++revision_;
    emit changed();
}
