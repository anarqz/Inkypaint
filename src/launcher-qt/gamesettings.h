// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "inifile.h"
#include <QObject>
#include <QVariantList>

/// Settings catalog for the nxnative Qt launcher (profile, display, controls & keybinds,
/// dynamic button icon packs, graphics quality, LAN/ZeroTier adapter selection, shaders).
class GameSettings : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList groups READ groups NOTIFY changed)
    Q_PROPERTY(bool exists READ exists NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    Q_PROPERTY(QString path READ path NOTIFY changed)
public:
    explicit GameSettings(QObject* parent = nullptr);
    void setPath(const QString& path);
    void setGame(const QString& game) { Q_UNUSED(game) }
    /// The settings file this object reads and writes (<workDir>/<titleId>.ini); empty
    /// until setPath. The joystick calibration file sits beside it with a .stickcal suffix.
    QString path() const { return path_; }
    QVariantList groups() const;
    bool exists() const;
    QString error() const { return error_; }
    int revision() const { return revision_; }

    Q_INVOKABLE QString value(const QString& key) const;
    Q_INVOKABLE void set(const QString& key, const QString& value);
    Q_INVOKABLE QString label(const QString& key) const;
    Q_INVOKABLE QVariantList adapters() const;
    Q_INVOKABLE QVariantList iconPacks() const;
    Q_INVOKABLE QVariantList kbmControls() const;
    Q_INVOKABLE QString kbmBinding(const QString& controlId, bool menuLayer) const;
    Q_INVOKABLE void setKbmBinding(const QString& controlId, bool menuLayer, const QString& value);
    Q_INVOKABLE void resetKbmBindings(bool menuLayer);
    Q_INVOKABLE QString sdlKeyNameForEvent(int key, quint32 nativeScanCode, int modifiers) const;
    Q_INVOKABLE void applyGraphicsPreset(const QString& name);
    Q_INVOKABLE void reload();
    Q_INVOKABLE void resetAll();
    void setRaw(const QString& key, const QString& value, const QString& section);
    QString raw(const QString& key, bool* found = nullptr) const { return file_.value(key, found); }
    void notifyLanguageChanged() { ++revision_; emit changed(); }

signals:
    void changed();

private:
    QVariantMap def(const QString& key) const;
    void writeIconPackRequest(const QString& request) const;
    void put(const QString& key, const QString& value, const QString& section);
    void save();
    QString path_;
    IniFile file_;
    QString error_;
    int revision_ = 0;
    bool loaded_ = false;
    bool lastExists_ = false;
    qint64 lastMtimeMs_ = 0;
    qint64 lastSize_ = -1;
};
