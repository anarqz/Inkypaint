// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "game.h"
#include "uimessage.h"
#include <QNetworkAccessManager>
#include <QObject>
#include <functional>

class Grid0Patches : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString tag READ tag NOTIFY changed)
    Q_PROPERTY(QString failure READ failure NOTIFY changed)
public:
    explicit Grid0Patches(QObject* parent = nullptr);
    QString status() const { return status_; }
    QString tag() const { return tag_; }
    QString failure() const { return failure_.text(); }
    void notifyLanguageChanged() { emit changed(); }

    static bool installed(const GamePaths& paths);
    static bool compiledIn(const GamePaths& paths);
    bool needsRecompile(const GamePaths& paths) const;
    void recompiled();
    void update(const GamePaths& paths);

signals:
    void changed();

private:
    void get(const QString& url, std::function<void(const QByteArray&, const QString& error)> done);
    void fail(const UiMessage& why);
    void setChanged(bool on);
    QNetworkAccessManager net_;
    QString status_ = "unknown", tag_;
    UiMessage failure_;
};
