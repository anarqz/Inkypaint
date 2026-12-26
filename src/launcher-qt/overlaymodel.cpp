// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "overlaymodel.h"
#include "grid0.h"
#include "onlinemodel.h"
#include <QJsonDocument>
#include <QJsonObject>

namespace {
// The website's matchmaking page and its JSON API (switchnet internal/web).
const char* kDefaultWeb = "https://linksol.doughston.dev";
constexpr int kToastMs = 5000;
}

OverlayModel::OverlayModel(OnlineModel* online, QObject* parent) : QObject(parent), online_(online) {
    connect(online, &OnlineModel::changed, this, [this] {
        emit friendsChanged();
        onFriends();
    });
    mmTimer_.setTimerType(Qt::CoarseTimer);
    connect(&mmTimer_, &QTimer::timeout, this, &OverlayModel::refreshMatchmaking);
    friendsTimer_.setTimerType(Qt::CoarseTimer);
    connect(&friendsTimer_, &QTimer::timeout, this, [this] {
        // OnlineModel's own 30 s refresh runs only for online play; this
        // reuses its calls rather than adding any.
        if (online_ && online_->signedIn()) online_->refreshIfStale(open_ ? 9 : 28);
    });
    toastTimer_.setSingleShot(true);
    connect(&toastTimer_, &QTimer::timeout, this, &OverlayModel::nextToast);
}

bool OverlayModel::signedIn() const { return sample_ || (online_ && online_->signedIn()); }
QVariantMap OverlayModel::me() const { return sample_ ? sampleMe_ : online_ ? online_->me() : QVariantMap(); }
QVariantList OverlayModel::friends() const { return sample_ ? sampleFriends_ : online_ ? online_->friends() : QVariantList(); }
QVariantList OverlayModel::incoming() const { return sample_ ? sampleIncoming_ : online_ ? online_->incoming() : QVariantList(); }
QString OverlayModel::friendsError() const { return sample_ || !online_ ? QString() : online_->error(); }

QUrl OverlayModel::webUrl(const QString& path) const {
    QString base = qEnvironmentVariable("INKYPAINT_WEB_URL");
    if (base.isEmpty()) base = QString::fromLatin1(kDefaultWeb);
    while (base.endsWith('/')) base.chop(1);
    return QUrl(base + path);
}

void OverlayModel::setOpen(bool open) {
    if (open_ == open) return;
    open_ = open;
    emit openChanged();
    if (open) {
        dismissToast(); // the panel replaces any toast
        if (online_ && online_->signedIn()) online_->refreshIfStale(9);
        refreshMatchmaking();
    }
    scheduleTimers();
}

void OverlayModel::setGameRunning(bool running) {
    if (running_ == running) return;
    running_ = running;
    sessionStart_ = running ? QDateTime::currentDateTime() : QDateTime();
    friendsBaseline_ = mmBaseline_ = false;
    friendState_.clear();
    incomingSeen_.clear();
    myRoom_.clear();
    myRoomPlayers_ = 0;
    toastQueue_.clear();
    if (!running) {
        open_ = false;
        emit openChanged();
        dismissToast();
        mm_.clear();
        mmError_.clear();
        emit mmChanged();
    }
    emit gameRunningChanged();
    scheduleTimers();
    if (running) {
        onFriends();
        refreshMatchmaking();
    }
}

void OverlayModel::setPerfHud(bool on) {
    if (perfHud_ == on) return;
    perfHud_ = on;
    emit perfHudChanged();
}

void OverlayModel::scheduleTimers() {
    // Never poll without a game; every 3 s / 10 s while the overlay is open,
    // every 15 s / 30 s for toasts while it is closed.
    if (!running_ || sample_) {
        mmTimer_.stop();
        friendsTimer_.stop();
        return;
    }
    mmTimer_.start(open_ ? 3000 : 15000);
    friendsTimer_.start(open_ ? 10000 : 30000);
}

void OverlayModel::refreshMatchmaking() {
    if (sample_ || !running_ || mmInFlight_) return;
    Grid0Session* session = online_ ? online_->session() : nullptr;
    if (!session || !online_->signedIn()) {
        if (mmError_.isEmpty() || !mm_.isEmpty()) {
            mm_.clear();
            mmError_ = tr("Sign in to LinkSol in the launcher's Online tab to see matchmaking.");
            emit mmChanged();
        }
        return;
    }
    mmInFlight_ = true;
    session->webCall("GET", webUrl("/matchmaking/data"), nullptr,
                     [self = QPointer<OverlayModel>(this)](const Grid0Response& r, const QString& error) {
                         if (!self) return;
                         self->mmInFlight_ = false;
                         if (!self->running_) return;
                         if (!error.isEmpty() || !r.ok()) {
                             // webCall has already signed in again once, so a 401 here means the
                             // website does not take the launcher's LinkSol token at all: a server
                             // without the launcher-token routes, not a signed-out player.
                             self->mmError_ = !error.isEmpty() ? error
                                 : r.status == 401 ? tr("The LinkSol website didn't accept the launcher's sign-in, so matchmaking can't load here yet. Your friends still work; the server needs an update for this tab.")
                                 : r.message();
                             emit self->mmChanged();
                             return;
                         }
                         const bool hadError = !self->mmError_.isEmpty();
                         self->mmError_.clear();
                         self->applyView(r.json().toVariantMap());
                         if (hadError) emit self->mmChanged();
                     });
}

void OverlayModel::mmAction(const QString& key, const QString& path, const QVariant& body) {
    if (!mmBusy_.isEmpty()) return;
    if (sample_) {
        showToast(tr("Test data"), tr("Would POST %1").arg(path));
        return;
    }
    Grid0Session* session = online_ ? online_->session() : nullptr;
    if (!session || !path.startsWith("/matchmaking/")) return;
    QJsonObject json = QJsonObject::fromVariantMap(body.toMap());
    mmBusy_ = key;
    emit mmChanged();
    session->webCall("POST", webUrl(path), &json,
                     [self = QPointer<OverlayModel>(this)](const Grid0Response& r, const QString& error) {
                         if (!self) return;
                         // The buttons wait on mmBusy_: its change is news even when the view isn't.
                         self->mmBusy_.clear();
                         if (!error.isEmpty() || !r.ok()) {
                             // webCall has already signed in again once, so a 401 here means the
                             // website does not take the launcher's LinkSol token at all: a server
                             // without the launcher-token routes, not a signed-out player.
                             self->mmError_ = !error.isEmpty() ? error
                                 : r.status == 401 ? tr("The LinkSol website didn't accept the launcher's sign-in, so matchmaking can't load here yet. Your friends still work; the server needs an update for this tab.")
                                 : r.message();
                             emit self->mmChanged();
                             return;
                         }
                         self->mmError_.clear();
                         self->applyView(r.json().toVariantMap());
                         emit self->mmChanged();
                     });
}

void OverlayModel::applyView(const QVariantMap& view) {
    // An unchanged answer leaves the page alone, since every change rebuilds its cards. The fetch
    // time stays too: the waiting times count up from it, and unchanged ones are that old.
    if (view != mm_) {
        mm_ = view;
        mmFetched_ = QDateTime::currentDateTime();
        emit mmChanged();
    }

    // Toasts for the player's own room: joining one, someone joining it, and
    // its match starting. The first view after the game starts is silent.
    const QStringList mine = view.value("mine").toStringList();
    QString room, phase;
    int players = 0;
    for (const QVariant& v : view.value("sessions").toList()) {
        const QVariantMap s = v.toMap();
        const QStringList ps = s.value("players").toStringList();
        bool in = false;
        for (const QString& id : mine) in = in || ps.contains(id);
        if (!in) continue;
        room = s.value("id").toString();
        phase = s.value("phase").toString();
        players = ps.size();
        break;
    }
    if (mmBaseline_ && !open_ && !room.isEmpty()) {
        if (room != myRoom_)
            showToast(tr("Room found"), tr("You're in a room with %n player(s).", nullptr, players));
        else if (phase == "starting" && myRoomPhase_ != "starting")
            showToast(tr("Match starting"), tr("Your match is starting."));
        else if (players > myRoomPlayers_)
            showToast(tr("Player joined"), tr("Your room has %n player(s) now.", nullptr, players));
    }
    mmBaseline_ = true;
    myRoom_ = room;
    myRoomPhase_ = phase;
    myRoomPlayers_ = players;
}

void OverlayModel::onFriends() {
    if (!running_ || sample_ || !online_ || !online_->signedIn() || online_->refreshed().isEmpty()) return;
    const bool announce = friendsBaseline_ && !open_;
    QHash<QString, QString> now;
    for (const QVariant& v : online_->friends()) {
        const QVariantMap f = v.toMap();
        const QString id = f.value("id").toString();
        const QString state = f.value("playing").toBool() ? "playing:" + f.value("appId").toString()
                            : f.value("online").toBool() ? "online" : "offline";
        now.insert(id, state);
        const QString before = friendState_.value(id, "offline");
        if (!announce || before == state) continue;
        const QString name = f.value("nickname").toString();
        if (state.startsWith("playing:") && !before.startsWith("playing:"))
            showToast(name, f.value("playingThisGame").toBool() ? tr("Started playing Splatoon 3") : tr("Started playing"), id);
        else if (state == "online" && before == "offline")
            showToast(name, tr("Is online"), id);
    }
    friendState_ = now;
    for (const QVariant& v : online_->incoming()) {
        const QVariantMap r = v.toMap();
        const QString id = r.value("id").toString();
        if (incomingSeen_.contains(id)) continue;
        incomingSeen_.insert(id);
        const QVariantMap other = r.value("other").toMap();
        if (announce)
            showToast(other.value("nickname").toString(), tr("Sent you a friend request"), other.value("id").toString());
    }
    friendsBaseline_ = true;
}

void OverlayModel::showToast(const QString& title, const QString& body, const QString& pid) {
    QVariantMap t{{"title", title}, {"body", body}, {"pid", pid}};
    if (toastQueue_.size() >= 4) return; // a burst (many friends at once) shows the first few
    toastQueue_.append(t);
    if (toast_.isEmpty()) nextToast();
}

void OverlayModel::dismissToast() {
    toastQueue_.clear();
    toastTimer_.stop();
    if (toast_.isEmpty()) return;
    toast_.clear();
    emit toastChanged();
}

void OverlayModel::nextToast() {
    toast_ = toastQueue_.isEmpty() ? QVariantMap() : toastQueue_.takeFirst();
    emit toastChanged();
    if (!toast_.isEmpty()) toastTimer_.start(kToastMs);
}

void OverlayModel::useSampleData() {
    sample_ = true;
    auto player = [](const char* id, const char* nick, const char* state, bool thisGame) {
        const QString st = QString::fromLatin1(state);
        return QVariantMap{{"id", id}, {"nickname", nick}, {"login", QString(nick).toLower()},
                           {"state", st}, {"playing", st == "PLAYING"}, {"online", st != "OFFLINE"},
                           {"playingThisGame", thisGame}, {"appId", thisGame ? "0100c2500fc20000" : ""},
                           {"friendCode", "SW-1234-5678-9012"}};
    };
    sampleMe_ = player("0000000000000001", "Nico", "PLAYING", true);
    sampleFriends_ = {player("00000000000000a1", "Marina", "PLAYING", true),
                      player("00000000000000a2", "Pearl", "PLAYING", false),
                      player("00000000000000a3", "Callie", "ONLINE", false),
                      player("00000000000000a4", "Marie", "OFFLINE", false),
                      player("00000000000000a5", "Agent 8", "OFFLINE", false)};
    sampleIncoming_ = {QVariantMap{{"id", "req1"}, {"other", player("00000000000000b1", "Big Man", "ONLINE", false)}}};
    const QByteArray view = R"({
      "defaultSize": 8, "versusGraceSeconds": 30, "coopGraceSeconds": 20, "waiting": 5, "botsWaiting": 2,
      "grizzcoBanned": false, "moderator": true, "mine": ["0000000000000001"],
      "modes": [
        {"mode": "regular_match_config", "size": 8, "overridden": false, "countdown": true, "countdownSeconds": 24,
         "paused": false, "waiting": [
           {"id": "t1", "userId": "0000000000000001", "waitingForSeconds": 41, "placing": false},
           {"id": "t2", "userId": "00000000000000a1", "members": ["00000000000000a3"], "waitingForSeconds": 75, "placing": false},
           {"id": "t3", "userId": "00000000000000c1", "waitingForSeconds": 12, "placing": false}]},
        {"mode": "coop_regular_config", "size": 4, "overridden": true, "countdown": false, "countdownSeconds": 0,
         "paused": false, "waiting": [{"id": "t4", "userId": "00000000000000c2", "waitingForSeconds": 130, "placing": false}]}
      ],
      "sessions": [
        {"id": "s1", "mode": "regular_match_config", "room": true, "players": ["0000000000000001", "00000000000000a1", "b000000000001234"],
         "loading": ["00000000000000a1"], "host": "0000000000000001", "createdAt": "2026-12-16T10:00:00Z", "phase": "connected",
         "forced": false, "teams": {"0000000000000001": "Alpha", "b000000000001234": "Bravo"}},
        {"id": "s2", "mode": "bankara_match_open_oneshot_config", "players": ["00000000000000c3", "00000000000000c4", "00000000000000c5", "00000000000000c6"],
         "host": "00000000000000c3", "createdAt": "2026-12-16T09:55:00Z", "phase": "ready", "forced": true},
        {"id": "s3", "mode": "coop_regular_config", "players": ["00000000000000c7", "00000000000000c8"], "host": "00000000000000c7",
         "createdAt": "2026-12-16T09:58:00Z", "phase": "rematch_waiting",
         "rematch": {"users": ["00000000000000c7", "00000000000000c8"], "countdownSeconds": 18, "limitSeconds": 90,
                     "held": false, "paused": false, "pausable": true}}
      ],
      "names": {
        "0000000000000001": {"nickname": "Nico", "username": "nico"},
        "00000000000000a1": {"nickname": "Marina", "username": "marina"},
        "00000000000000a3": {"nickname": "Callie", "username": "callie"},
        "00000000000000c1": {"nickname": "Squidward", "username": "sq"},
        "00000000000000c2": {"nickname": "Grizz", "username": "grizz"},
        "00000000000000c3": {"nickname": "Frye", "username": "frye"},
        "00000000000000c4": {"nickname": "Shiver", "username": "shiver"},
        "00000000000000c5": {"nickname": "Big Man", "username": "bigman"},
        "00000000000000c6": {"nickname": "Judd", "username": "judd"},
        "00000000000000c7": {"nickname": "Lil' Judd", "username": "liljudd"},
        "00000000000000c8": {"nickname": "Sheldon", "username": "sheldon"}}
    })";
    mm_ = QJsonDocument::fromJson(view).object().toVariantMap();
    mmFetched_ = QDateTime::currentDateTime();
    emit friendsChanged();
    emit mmChanged();
    scheduleTimers();
}
