// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "game.h"
#include "gamesettings.h"
#include "uimessage.h"
#include <QObject>
#include <QVariantList>
#include <QVariantMap>

/// The Mods page: manages <workDir>/grid0-mods, tracks enabled/disabled mods via mods_off= in the
/// game's .ini, and installs mods from folders or archives (.zip, .7z, .rar). RomFS and SDMC mods
/// layer immediately at game launch; ExeFS code mods (.ips/.pchtxt or replacement NSOs) trigger a
/// recompile prompt. LinkSol's own grid0plus-* folders stay managed by the Online page.
class ModsModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList mods READ mods NOTIFY changed) // {name, issue, on, romfs, sdmc, code}
    Q_PROPERTY(bool needsRecompile READ needsRecompile NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QString notice READ notice NOTIFY changed)
public:
    ModsModel(const GamePaths* paths, GameSettings* settings, QObject* parent = nullptr);
    QVariantList mods() const;
    bool needsRecompile() const { return needsRecompile_; }
    bool busy() const { return busy_; }
    QString error() const { return error_.text(); }
    QString notice() const { return notice_.text(); }
    QString folder() const;
    void notifyLanguageChanged() { emit changed(); }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void setOn(const QString& name, bool on);
    Q_INVOKABLE void remove(const QString& name);
    Q_INVOKABLE void add(const QString& source); // a folder or an archive (.zip, .7z, .rar), a path or a file: URL
    Q_INVOKABLE void reveal();
    Q_INVOKABLE void dismiss();

signals:
    void changed();

private:
    void finished(const QStringList& added, const UiMessage& error);
    const GamePaths* paths_;
    GameSettings* settings_;
    struct Mod { QVariantMap fields; UiMessage issue; };
    QList<Mod> mods_;
    bool needsRecompile_ = false;
    bool busy_ = false;
    UiMessage error_, notice_;
};
