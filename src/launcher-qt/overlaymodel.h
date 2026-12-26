// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

class OnlineModel;

// What the in-game overlay (OverlayPanel.qml) shows: friends from
// OnlineModel, the LinkSol website's matchmaking view, and the toasts the
// launcher shows over the game while the overlay is closed. OverlayHost
// draws it; this holds the data and is the `overlay` context property.
class OverlayModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool open READ open NOTIFY openChanged)
    Q_PROPERTY(bool gameRunning READ gameRunning NOTIFY gameRunningChanged)
    Q_PROPERTY(QDateTime sessionStart READ sessionStart NOTIFY gameRunningChanged)
    Q_PROPERTY(bool perfHud READ perfHud NOTIFY perfHudChanged)
    Q_PROPERTY(bool signedIn READ signedIn NOTIFY friendsChanged)
    Q_PROPERTY(QVariantMap me READ me NOTIFY friendsChanged)
    Q_PROPERTY(QVariantList friends READ friends NOTIFY friendsChanged)
    Q_PROPERTY(QVariantList incoming READ incoming NOTIFY friendsChanged)
    Q_PROPERTY(QString friendsError READ friendsError NOTIFY friendsChanged)
    Q_PROPERTY(QVariantMap mm READ mm NOTIFY mmChanged)
    Q_PROPERTY(QString mmError READ mmError NOTIFY mmChanged)
    Q_PROPERTY(bool mmLoaded READ mmLoaded NOTIFY mmChanged)
    Q_PROPERTY(QDateTime mmFetched READ mmFetched NOTIFY mmChanged)
    Q_PROPERTY(QString mmBusy READ mmBusy NOTIFY mmChanged)
    Q_PROPERTY(QVariantMap toast READ toast NOTIFY toastChanged)
    Q_PROPERTY(bool sample READ sample CONSTANT)

public:
    explicit OverlayModel(OnlineModel* online, QObject* parent = nullptr);

    bool open() const { return open_; }
    bool gameRunning() const { return running_; }
    QDateTime sessionStart() const { return sessionStart_; }
    bool perfHud() const { return perfHud_; }
    bool signedIn() const;
    QVariantMap me() const;
    QVariantList friends() const;
    QVariantList incoming() const;
    QString friendsError() const;
    QVariantMap mm() const { return mm_; }
    QString mmError() const { return mmError_; }
    bool mmLoaded() const { return !mm_.isEmpty(); }
    QDateTime mmFetched() const { return mmFetched_; }
    QString mmBusy() const { return mmBusy_; }
    QVariantMap toast() const { return toast_; }
    bool sample() const { return sample_; }

    // From OverlayHost.
    void setOpen(bool open);
    void setGameRunning(bool running);
    void setPerfHud(bool on);
    // Test-only data for the self-test (INKYPAINT_OVERLAY_SELFTEST).
    void useSampleData();

    // POSTs a matchmaking action (path under the website, as the site's
    // page does) and takes the view it answers with. `key` marks it busy.
    Q_INVOKABLE void mmAction(const QString& key, const QString& path, const QVariant& body = {});
    Q_INVOKABLE void refreshMatchmaking();
    Q_INVOKABLE void requestClose() { emit closeRequested(); }
    Q_INVOKABLE void requestPerfHud(bool on) { emit perfHudRequested(on); }
    Q_INVOKABLE void dismissToast();
    Q_INVOKABLE void showToast(const QString& title, const QString& body, const QString& pid = {});

signals:
    void openChanged();
    void gameRunningChanged();
    void perfHudChanged();
    void friendsChanged();
    void mmChanged();
    void toastChanged();
    void closeRequested();
    void perfHudRequested(bool on);

private:
    QUrl webUrl(const QString& path) const;
    void applyView(const QVariantMap& view);
    void scheduleTimers();
    void onFriends();
    void nextToast();

    QPointer<OnlineModel> online_;
    bool open_ = false, running_ = false, perfHud_ = false, sample_ = false;
    QDateTime sessionStart_;
    QVariantMap mm_;
    QString mmError_, mmBusy_;
    QDateTime mmFetched_;
    bool mmInFlight_ = false;
    QTimer mmTimer_, friendsTimer_, toastTimer_;
    QVariantList sampleFriends_, sampleIncoming_;
    QVariantMap sampleMe_;

    // Toast baselines: the first snapshot after the game starts is silent.
    bool friendsBaseline_ = false, mmBaseline_ = false;
    QHash<QString, QString> friendState_; // id -> "offline" / "online" / "playing:<app>"
    QSet<QString> incomingSeen_;
    QString myRoom_;
    int myRoomPlayers_ = 0;
    QString myRoomPhase_;
    QVariantMap toast_;
    QList<QVariantMap> toastQueue_;
};
