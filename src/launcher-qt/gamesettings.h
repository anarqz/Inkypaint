// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "inifile.h"
#include <QObject>
#include <QVariantList>

/// Minimal settings catalog for the nxnative Windows x86-64 + Vulkan launcher
/// (player nickname, language, docked/handheld mode, frame rate cap, and online keys).
class GameSettings : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList groups READ groups CONSTANT)
    Q_PROPERTY(bool exists READ exists NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(int revision READ revision NOTIFY changed)
public:
    explicit GameSettings(QObject* parent = nullptr);
    void setPath(const QString& path);
    void setGame(const QString& game) { Q_UNUSED(game) }
    QVariantList groups() const;
    bool exists() const;
    QString error() const { return error_; }
    int revision() const { return revision_; }

    Q_INVOKABLE QString value(const QString& key) const;
    Q_INVOKABLE void set(const QString& key, const QString& value);
    Q_INVOKABLE QString label(const QString& key) const;
    Q_INVOKABLE void reload();
    Q_INVOKABLE void resetAll();
    void setRaw(const QString& key, const QString& value, const QString& section);
    QString raw(const QString& key, bool* found = nullptr) const { return file_.value(key, found); }

signals:
    void changed();

private:
    QVariantMap def(const QString& key) const;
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
