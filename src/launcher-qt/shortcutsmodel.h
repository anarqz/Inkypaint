// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "appmodel.h"
#include "uimessage.h"
#include <QObject>
#include <QVariantList>

class ShortcutsModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QVariantList accounts READ accounts NOTIFY changed)
public:
    explicit ShortcutsModel(AppModel* app);
    QString status() const { return status_.text(); }
    bool busy() const { return busy_; }
    QVariantList accounts() const;
    Q_INVOKABLE void refreshAccounts() { emit changed(); }
    Q_INVOKABLE void desktop();
    Q_INVOKABLE void steam(const QString& account);
    Q_INVOKABLE void chooseArtwork(const QUrl& image);
private:
    QString artwork();
    void exportSteam(const QString& account);
    AppModel* app_;
    UiMessage status_;
    bool busy_ = false;
signals:
    void changed();
};
