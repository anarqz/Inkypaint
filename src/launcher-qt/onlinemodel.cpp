// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "onlinemodel.h"
#include "gamesettings.h"
#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QSaveFile>
#include <QSettings>
#include <algorithm>
#include <cstring>
#include <memory>

static const QString kNetwork = QStringLiteral("Network");

namespace {
// 248-byte little-endian friend record shared with dm/host/hle_friends.c & dm/pc/aot/runtime/horizon_services.cpp.
struct Grid0FriendBin {
    quint64 id = 0;
    quint64 title = 0;
    quint32 state = 0;
    quint8 favorite = 0;
    char nickname[33]{};
    quint8 field[0xc0]{};
    quint8 reserved[2]{};
};
static_assert(sizeof(Grid0FriendBin) == 248);
}

OnlineModel::OnlineModel(QObject* parent) : QObject(parent) {
    QSettings s;
    const bool pluginOnline = !Library::plugins().isEmpty(); // the game does not sign in to LinkSol then
    if (!pluginOnline) username_ = Grid0Credentials::savedAccount();
    if (username_.isEmpty() && !pluginOnline) username_ = s.value("grid0User").toString();
    server_ = s.value("grid0Server", Grid0::defaultServer).toString();
    if (!username_.isEmpty()) {
        QString storedServer;
        const QString password = Grid0Credentials::load(username_, &storedServer);
        if (!password.isNull()) {
            if (!storedServer.isEmpty()) server_ = storedServer;
            session_ = new Grid0Session(server_, username_, password, this);
            account_ = "signedIn";
            s.setValue("grid0User", username_);
            s.setValue("grid0Server", server_);
        }
    }
    connect(&patches_, &Grid0Patches::changed, this, &OnlineModel::changed);

    friendsTimer_.setInterval(30000);
    connect(&friendsTimer_, &QTimer::timeout, this, [this] {
        if (gameRunning_ && session_) refresh();
    });
    presenceTimer_.setInterval(60000);
    connect(&presenceTimer_, &QTimer::timeout, this, [this] {
        if (gameRunning_ && session_) session_->setGamePresence(activePaths_.titleID, true);
    });
}

void OnlineModel::setSettings(GameSettings* settings) {
    settings_ = settings;
    emit changed();
}

void OnlineModel::setGamePaths(const GamePaths& paths) {
    if (activePaths_.data == paths.data) return;
    activePaths_ = paths;
}

bool OnlineModel::playsOnline() const { return signedIn() && settings_ && settings_->raw("grid0") == "1"; }

QString OnlineModel::playerName() const {
    const QString nickname = me_.value("nickname").toString().trimmed();
    return nickname.isEmpty() ? username_ : nickname;
}

void OnlineModel::setPlaysOnline(bool on) {
    if (!settings_) return;
    settings_->setRaw("grid0", on ? "1" : "0", kNetwork);
    settings_->setRaw("grid0_dev", "0", kNetwork);
    if (on) {
        settings_->setRaw("network", "1", kNetwork);
        settings_->setRaw("grid0_user", username_, kNetwork);
        settings_->setRaw("grid0_server", server_, kNetwork);
    }
    emit changed();
}

bool OnlineModel::devServer() const {
    return settings_ && settings_->raw("grid0") == "1" && settings_->raw("grid0_dev") == "1";
}
QString OnlineModel::devCaFile() const { return settings_ ? settings_->raw("grid0_ca_file") : QString(); }

void OnlineModel::setDevServer(bool on, const QString& caFile) {
    if (!settings_) return;
    settings_->setRaw("grid0_dev", on ? "1" : "0", kNetwork);
    settings_->setRaw("grid0_ca_file", caFile.trimmed(), kNetwork);
    if (on) {
        settings_->setRaw("grid0", "1", kNetwork);
        settings_->setRaw("network", "1", kNetwork);
        settings_->setRaw("grid0_server", "", kNetwork);
    } else {
        settings_->setRaw("grid0", signedIn() ? "1" : "0", kNetwork);
        if (signedIn()) {
            settings_->setRaw("grid0_user", username_, kNetwork);
            settings_->setRaw("grid0_server", server_, kNetwork);
        }
    }
    emit changed();
}

void OnlineModel::writeFriendsSnapshot(const GamePaths& paths) {
    if (paths.workDir().isEmpty()) return;
    QDir().mkpath(paths.workDir());
    QByteArray blob;
    const int count = qMin(friends_.size(), 300);
    blob.reserve(count * int(sizeof(Grid0FriendBin)));
    for (int i = 0; i < count; ++i) {
        const QVariantMap m = friends_.at(i).toMap();
        bool idOk = false;
        const quint64 id = m.value("id").toString().toULongLong(&idOk, 16);
        if (!idOk || !id) continue;
        Grid0FriendBin rec{};
        rec.id = id;
        bool titleOk = false;
        rec.title = m.value("appId").toString().toULongLong(&titleOk, 16);
        const QString st = m.value("state").toString();
        rec.state = (st == "PLAYING") ? 2u : (st == "ONLINE") ? 1u : 0u;
        rec.favorite = m.value("favorite").toBool() ? 1u : 0u;
        const QByteArray nick = m.value("nickname").toString().toUtf8();
        std::memcpy(rec.nickname, nick.constData(), size_t(qMin(nick.size(), 32)));
        const QByteArray field = QByteArray::fromBase64(m.value("appField").toString().toLatin1());
        if (!field.isEmpty()) std::memcpy(rec.field, field.constData(), size_t(qMin(field.size(), 0xc0)));
        blob.append(reinterpret_cast<const char*>(&rec), int(sizeof(rec)));
    }
    QSaveFile out(paths.friendsFile());
    if (out.open(QIODevice::WriteOnly)) {
        out.write(blob);
        out.commit();
    }
}

void OnlineModel::fetchFriendAvatars(const GamePaths& paths) {
    if (!session_ || friends_.isEmpty() || paths.imagesDir().isEmpty()) return;
    QDir().mkpath(paths.imagesDir());
    for (const QVariant& v : friends_) {
        const QVariantMap m = v.toMap();
        const QString url = m.value("imageUrl").toString();
        bool idOk = false;
        const quint64 id = m.value("id").toString().toULongLong(&idOk, 16);
        if (url.isEmpty() || !idOk || !id) continue;
        const QString dest = QDir(paths.imagesDir()).filePath(QString("%1.jpg").arg(id, 16, 16, QLatin1Char('0')));
        if (QFileInfo(dest).isFile()) continue;
        session_->profileImage(url, [dest](const QByteArray& jpeg, const QString& err) {
            if (!err.isEmpty() || jpeg.isEmpty()) return;
            QSaveFile out(dest);
            if (out.open(QIODevice::WriteOnly)) { out.write(jpeg); out.commit(); }
        });
    }
}

void OnlineModel::prepareOnlineLaunch(const GamePaths& paths,
                                      std::function<void(const QByteArray&, const QString&, const QString&)> done) {
    if (!session_) {
        done({}, tr("Sign in to LinkSol before playing online."), {});
        return;
    }
    activePaths_ = paths;
    session_->gameCredential([this, paths, done](const QByteArray& payload, const QString& err) {
        if (!err.isEmpty()) {
            done({}, err, {});
            return;
        }
        // Best-effort refresh of friends snapshot and BCAT before launching the game.
        auto pending = std::make_shared<int>(3);
        auto deliveryError = std::make_shared<QString>();
        auto complete = [pending, payload, done, deliveryError] {
            if (--(*pending) == 0) done(payload, {}, *deliveryError);
        };
        session_->call("GET", "/emulator/v1/me", nullptr, [this, complete](const Grid0Response& r, const QString& why) {
            if (why.isEmpty() && r.ok()) me_ = grid0Player(r.json());
            complete();
        });
        session_->call("GET", "/emulator/v1/friends", nullptr, [this, paths, complete](const Grid0Response& r, const QString& ferr) {
            if (ferr.isEmpty() && r.ok()) {
                QList<QVariantMap> list;
                for (const QJsonValue& v : r.json().value("friends").toArray()) {
                    const QVariantMap p = grid0Player(v.toObject());
                    if (!p.value("id").toString().isEmpty()) list.append(p);
                }
                friends_.clear();
                for (const QVariantMap& p : list) friends_.append(p);
                writeFriendsSnapshot(paths);
                fetchFriendAvatars(paths);
                emit changed();
            } else {
                writeFriendsSnapshot(paths);
            }
            complete();
        });
        session_->syncBcat(paths.titleID, paths.bcatDir(), [complete, deliveryError](const QString& error) {
            *deliveryError = error;
            complete();
        });
    });
}

void OnlineModel::setGameRunning(bool running, const GamePaths& paths) {
    gameRunning_ = running;
    activePaths_ = paths;
    if (running && session_ && playsOnline()) {
        session_->setGamePresence(paths.titleID, true);
        friendsTimer_.start();
        presenceTimer_.start();
    } else {
        friendsTimer_.stop();
        presenceTimer_.stop();
        if (session_ && playsOnline()) session_->setGamePresence(paths.titleID, false);
    }
}

void OnlineModel::signIn(const QString& user, const QString& password, const QString& serverText) {
    if (account_ == "signingIn" || gameRunning_) return;
    QString username = user.trimmed(), server = serverText.trimmed().isEmpty() ? Grid0::defaultServer : serverText.trimmed();
    if (username.isEmpty() || password.isEmpty()) {
        error_ = uiMessage("Enter your LinkSol user name and password.");
        emit changed();
        return;
    }
    account_ = "signingIn";
    error_.clear();
    emit changed();
    auto* candidate = new Grid0Session(server, username, password, this);
    candidate->call("GET", "/emulator/v1/me", nullptr,
                    [this, candidate, username, password, server](const Grid0Response& r, const QString& why) {
                        QString problem = !why.isEmpty() ? why : !r.ok() ? r.message() : QString();
                        QString stored;
                        if (problem.isEmpty() && !Grid0Credentials::save(username, password, server, &stored)) problem = stored;
                        if (!problem.isEmpty()) {
                            candidate->deleteLater();
                            account_ = session_ ? "signedIn" : "signedOut";
                            error_ = problem;
                            emit changed();
                            return;
                        }
                        username_ = username;
                        server_ = server;
                        QSettings s;
                        s.setValue("grid0User", username);
                        s.setValue("grid0Server", server);
                        if (session_) session_->deleteLater();
                        session_ = candidate;
                        busy_.clear();
                        supportLogResult_.clear();
                        refreshing_ = 0;
                        me_ = grid0Player(r.json());
                        friends_.clear();
                        incoming_.clear();
                        outgoing_.clear();
                        refreshed_ = {};
                        notice_.clear();
                        account_ = "signedIn";
                        setPlaysOnline(true);
                        emit signedInSuccessfully();
                        refresh();
                    });
}

void OnlineModel::signOut() {
    if (account_ == "signingIn" || gameRunning_) return;
    setPlaysOnline(false);
    Grid0Credentials::remove(username_);
    if (session_) session_->deleteLater();
    session_ = nullptr;
    friendsTimer_.stop();
    presenceTimer_.stop();
    busy_.clear();
    supportLogResult_.clear();
    refreshing_ = 0;
    me_.clear();
    friends_.clear();
    incoming_.clear();
    outgoing_.clear();
    refreshed_ = QDateTime();
    error_.clear();
    account_ = "signedOut";
    emit changed();
}

void OnlineModel::refreshIfStale(int maxAgeSecs) {
    if (!session_ || refreshing_) return;
    if (refreshed_.isValid() && refreshed_.secsTo(QDateTime::currentDateTime()) < maxAgeSecs) return;
    refresh();
}

void OnlineModel::refresh() {
    if (!signedIn() || !session_ || refreshing_) return;
    refreshing_ = 3;
    const QPointer<Grid0Session> source = session_;
    auto failure = std::make_shared<QString>();
    auto landed = [this, failure](const QString& why) {
        if (!why.isEmpty() && failure->isEmpty()) *failure = why;
        if (--refreshing_) return;
        if (failure->isEmpty()) {
            refreshed_ = QDateTime::currentDateTime();
            error_.clear();
            if (!activePaths_.data.isEmpty()) {
                writeFriendsSnapshot(activePaths_);
                fetchFriendAvatars(activePaths_);
            }
        } else {
            error_ = *failure;
        }
        emit changed();
    };
    session_->call("GET", "/emulator/v1/me", nullptr, [this, source, landed](const Grid0Response& r, const QString& why) {
        if (!source || source != session_) return;
        if (why.isEmpty() && r.ok()) me_ = grid0Player(r.json());
        landed(!why.isEmpty() ? why : r.ok() ? QString() : r.message());
    });
    session_->call("GET", "/emulator/v1/friends", nullptr, [this, source, landed](const Grid0Response& r, const QString& why) {
        if (!source || source != session_) return;
        if (why.isEmpty() && r.ok()) {
            QList<QVariantMap> list;
            for (const QJsonValue& v : r.json().value("friends").toArray()) {
                QVariantMap p = grid0Player(v.toObject());
                if (!p.value("id").toString().isEmpty()) list.append(p);
            }
            std::sort(list.begin(), list.end(), [](const QVariantMap& a, const QVariantMap& b) {
                if (a["online"] != b["online"]) return a["online"].toBool();
                if (a["favorite"] != b["favorite"]) return a["favorite"].toBool();
                return a["nickname"].toString().compare(b["nickname"].toString(), Qt::CaseInsensitive) < 0;
            });
            friends_.clear();
            for (const QVariantMap& p : list) friends_.append(p);
        }
        landed(!why.isEmpty() ? why : r.ok() ? QString() : r.message());
    });
    session_->call("GET", "/emulator/v1/friend-requests", nullptr, [this, source, landed](const Grid0Response& r, const QString& why) {
        if (!source || source != session_) return;
        if (why.isEmpty() && r.ok()) {
            auto read = [&r](const char* key) {
                QVariantList out;
                for (const QJsonValue& v : r.json().value(key).toArray()) {
                    QJsonObject e = v.toObject();
                    if (!e.value("id").isString()) continue;
                    out.append(QVariantMap{{"id", e.value("id").toString()}, {"other", grid0Player(e.value("other").toObject())}});
                }
                return out;
            };
            incoming_ = read("incoming");
            outgoing_ = read("outgoing");
        }
        landed(!why.isEmpty() ? why : r.ok() ? QString() : r.message());
    });
}

void OnlineModel::uploadSupportLogs(const QString& game, const QJsonObject& logs) {
    if (!session_ || busy_.contains("supportLogs")) return;
    supportLogResult_.clear();
    if (logs.isEmpty()) {
        supportLogResult_ = uiMessage("No game logs were found.");
        emit changed();
        return;
    }
    busy_.insert("supportLogs");
    emit changed();
    const QJsonObject body{{"game", game}, {"logs", logs}};
    auto* session = session_.data();
    session->call("POST", "/emulator/v1/support-logs", &body, [this, session](const Grid0Response& r, const QString& why) {
        if (session_ != session) return;
        busy_.remove("supportLogs");
        if (why.isEmpty() && r.ok())
            supportLogResult_ = uiMessage("Logs sent to LinkSol support. %1", r.json().value("report").toString());
        else
            supportLogResult_ = why.isEmpty() ? r.message() : why;
        emit changed();
    });
}

void OnlineModel::act(const QString& key, const QString& method, const QString& path, const QJsonObject* json,
                      const UiMessage& done, std::function<void()> after) {
    if (!session_ || busy_.contains(key)) return;
    busy_.insert(key);
    emit changed();
    const QPointer<Grid0Session> source = session_;
    session_->call(method, path, json, [this, source, key, done, after](const Grid0Response& r, const QString& why) {
        if (!source || source != session_) return;
        busy_.remove(key);
        if (why.isEmpty() && r.ok()) {
            error_.clear();
            notice_ = done;
            if (after) after();
            refresh();
        } else {
            error_ = !why.isEmpty() ? why : r.message();
        }
        emit changed();
    });
}

void OnlineModel::sendRequest(const QString& code) {
    QString digits;
    for (QChar c : code)
        if (c.isDigit()) digits += c;
    if (digits.size() != 12) {
        error_ = uiMessage("A friend code has twelve digits: SW-1234-5678-9012.");
        emit changed();
        return;
    }
    QString formatted = "SW-" + digits.mid(0, 4) + "-" + digits.mid(4, 4) + "-" + digits.mid(8, 4);
    QJsonObject json{{"friendCode", formatted}};
    act(formatted, "POST", "/emulator/v1/friend-requests", &json, uiMessage("Friend request sent to %1.", formatted),
        [this] { emit requestSent(); });
}
void OnlineModel::accept(const QString& id, const QString& nickname) {
    QJsonObject json;
    act(id, "POST", "/emulator/v1/friend-requests/" + id + "/accept", &json, uiMessage("You and %1 are friends now.", nickname));
}
void OnlineModel::decline(const QString& id) {
    QJsonObject json;
    act(id, "POST", "/emulator/v1/friend-requests/" + id + "/deny", &json, QString());
}
void OnlineModel::cancel(const QString& id) {
    QJsonObject json;
    act(id, "POST", "/emulator/v1/friend-requests/" + id + "/cancel", &json, QString());
}
void OnlineModel::remove(const QString& id, const QString& nickname) {
    act(id, "DELETE", "/emulator/v1/friends/" + id, nullptr, uiMessage("%1 was removed from your friends.", nickname));
}
void OnlineModel::dismissNotice() {
    notice_.clear();
    emit changed();
}
void OnlineModel::copy(const QString& text) { QGuiApplication::clipboard()->setText(text); }
