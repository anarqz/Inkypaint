// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "onlinemodel.h"
#include "gamesettings.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QJsonArray>
#include <QSettings>
#include <algorithm>
#include <memory>

static const QString network = "Network";

OnlineModel::OnlineModel(QObject* parent) : QObject(parent) {
    QSettings s;
    username_ = s.value("linksolUser").toString();
    // Old Windows builds saved the credential but couldn't persist QSettings
    // with an empty organization. load() still checks/decrypts it below.
    if (username_.isEmpty()) username_ = LinkSolCredentials::savedAccount();
    server_ = s.value("linksolServer", LinkSol::defaultServer).toString();
    if (!username_.isEmpty()) {
        QString password = LinkSolCredentials::load(username_);
        if (!password.isNull()) {
            session_ = new LinkSolSession(server_, username_, password, this);
            account_ = "signedIn";
            s.setValue("linksolUser", username_);
        }
    }
    connect(&patches_, &LinkSolPatches::changed, this, &OnlineModel::changed);
}

void OnlineModel::setSettings(GameSettings* settings) {
    settings_ = settings;
    emit changed();
}

bool OnlineModel::playsOnline() const { return signedIn() && settings_ && settings_->raw("linksol") == "1"; }

void OnlineModel::setPlaysOnline(bool on) {
    if (!settings_) return;
    settings_->setRaw("linksol", on ? "1" : "0", network);
    settings_->setRaw("linksol_dev", "0", network); // LinkSol itself, never the dev server
    if (on) {
        settings_->setRaw("network", "1", network); // LinkSol needs the game online
        settings_->setRaw("linksol_user", username_, network);
        settings_->setRaw("linksol_server", server_, network);
    }
    emit changed();
}

QString OnlineModel::passwordForGame() const {
    return playsOnline() && !devServer() ? LinkSolCredentials::load(username_) : QString();
}

bool OnlineModel::devServer() const {
    return settings_ && settings_->raw("linksol") == "1" && settings_->raw("linksol_dev") == "1";
}
QString OnlineModel::devCaFile() const { return settings_ ? settings_->raw("linksol_ca_file") : QString(); }

void OnlineModel::setDevServer(bool on, const QString& caFile) {
    if (!settings_) return;
    settings_->setRaw("linksol_dev", on ? "1" : "0", network);
    settings_->setRaw("linksol_ca_file", caFile.trimmed(), network);
    if (on) {
        settings_->setRaw("linksol", "1", network);
        settings_->setRaw("network", "1", network);
        settings_->setRaw("linksol_server", "", network); // the runtime's dev default, 127.0.0.1
        settings_->setRaw("linksol_nat", "", network);
    } else {
        // back to LinkSol itself while signed in to it, else offline
        settings_->setRaw("linksol", signedIn() ? "1" : "0", network);
        if (signedIn()) {
            settings_->setRaw("linksol_user", username_, network);
            settings_->setRaw("linksol_server", server_, network);
        }
    }
    emit changed();
}

void OnlineModel::signIn(const QString& user, const QString& password, const QString& serverText) {
    QString username = user.trimmed(), server = serverText.trimmed().isEmpty() ? LinkSol::defaultServer : serverText.trimmed();
    if (username.isEmpty() || password.isEmpty()) {
        error_ = tr("Enter your LinkSol user name and password.");
        emit changed();
        return;
    }
    account_ = "signingIn";
    error_.clear();
    emit changed();
    auto* candidate = new LinkSolSession(server, username, password, this);
    candidate->call("GET", "/emulator/v1/me", nullptr,
                    [this, candidate, username, password, server](const LinkSolResponse& r, const QString& why) {
                        QString problem = !why.isEmpty() ? why : !r.ok() ? r.message() : QString();
                        QString stored;
                        if (problem.isEmpty() && !LinkSolCredentials::save(username, password, &stored)) problem = stored;
                        if (!problem.isEmpty()) {
                            candidate->deleteLater();
                            account_ = session_ ? "signedIn" : "signedOut";
                            error_ = problem;
                            emit changed();
                            return;
                        }
                        if (username_ != username && !username_.isEmpty()) LinkSolCredentials::remove(username_);
                        username_ = username;
                        server_ = server;
                        QSettings s;
                        s.setValue("linksolUser", username);
                        s.setValue("linksolServer", server);
                        if (session_) session_->deleteLater();
                        session_ = candidate;
                        busy_.remove("supportLogs");
                        supportLogResult_.clear();
                        refreshing_ = 0; // the old session's answers never come
                        me_ = linksolPlayer(r.json());
                        account_ = "signedIn";
                        setPlaysOnline(true);
                        refresh();
                    });
}

void OnlineModel::signOut() {
    setPlaysOnline(false);
    LinkSolCredentials::remove(username_);
    if (session_) session_->deleteLater();
    session_ = nullptr;
    busy_.remove("supportLogs");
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

/// The account, its friends and its requests, fetched together
void OnlineModel::refresh() {
    if (!session_ || refreshing_) return;
    refreshing_ = 3;
    auto failure = std::make_shared<QString>();
    auto landed = [this, failure](const QString& why) {
        if (!why.isEmpty() && failure->isEmpty()) *failure = why;
        if (--refreshing_) return;
        if (failure->isEmpty()) {
            refreshed_ = QDateTime::currentDateTime();
            error_.clear();
        } else {
            error_ = *failure;
        }
        emit changed();
    };
    session_->call("GET", "/emulator/v1/me", nullptr, [this, landed](const LinkSolResponse& r, const QString& why) {
        if (why.isEmpty() && r.ok()) me_ = linksolPlayer(r.json());
        landed(!why.isEmpty() ? why : r.ok() ? QString() : r.message());
    });
    session_->call("GET", "/emulator/v1/friends", nullptr, [this, landed](const LinkSolResponse& r, const QString& why) {
        if (why.isEmpty() && r.ok()) {
            QList<QVariantMap> list;
            for (const QJsonValue& v : r.json().value("friends").toArray()) {
                QVariantMap p = linksolPlayer(v.toObject());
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
    session_->call("GET", "/emulator/v1/friend-requests", nullptr, [this, landed](const LinkSolResponse& r, const QString& why) {
        if (why.isEmpty() && r.ok()) {
            auto read = [&r](const char* key) {
                QVariantList out;
                for (const QJsonValue& v : r.json().value(key).toArray()) {
                    QJsonObject e = v.toObject();
                    if (!e.value("id").isString()) continue;
                    out.append(QVariantMap{{"id", e.value("id").toString()}, {"other", linksolPlayer(e.value("other").toObject())}});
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
        supportLogResult_ = tr("No game logs were found.");
        emit changed();
        return;
    }
    busy_.insert("supportLogs");
    emit changed();
    const QJsonObject body{{"game", game}, {"logs", logs}};
    auto* session = session_.data();
    session->call("POST", "/emulator/v1/support-logs", &body, [this, session](const LinkSolResponse& r, const QString& why) {
        if (session_ != session) return;
        busy_.remove("supportLogs");
        if (why.isEmpty() && r.ok())
            supportLogResult_ = tr("Logs sent to LinkSol support. %1").arg(r.json().value("report").toString());
        else
            supportLogResult_ = why.isEmpty() ? r.message() : why;
        emit changed();
    });
}

void OnlineModel::act(const QString& key, const QString& method, const QString& path, const QJsonObject* json,
                      const QString& done, std::function<void()> after) {
    if (!session_ || busy_.contains(key)) return;
    busy_.insert(key);
    emit changed();
    session_->call(method, path, json, [this, key, done, after](const LinkSolResponse& r, const QString& why) {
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

/// A request to the friend code given (SW-1234-5678-9012, or its twelve digits)
void OnlineModel::sendRequest(const QString& code) {
    QString digits;
    for (QChar c : code)
        if (c.isDigit()) digits += c;
    if (digits.size() != 12) {
        error_ = tr("A friend code has twelve digits: SW-1234-5678-9012.");
        emit changed();
        return;
    }
    QString formatted = "SW-" + digits.mid(0, 4) + "-" + digits.mid(4, 4) + "-" + digits.mid(8, 4);
    QJsonObject json{{"friendCode", formatted}};
    act(formatted, "POST", "/emulator/v1/friend-requests", &json, tr("Friend request sent to %1.").arg(formatted),
        [this] { emit requestSent(); });
}
void OnlineModel::accept(const QString& id, const QString& nickname) {
    QJsonObject json;
    act(id, "POST", "/emulator/v1/friend-requests/" + id + "/accept", &json, tr("You and %1 are friends now.").arg(nickname));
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
    act(id, "DELETE", "/emulator/v1/friends/" + id, nullptr, tr("%1 was removed from your friends.").arg(nickname)
);
}
void OnlineModel::dismissNotice() {
    notice_.clear();
    emit changed();
}
void OnlineModel::copy(const QString& text) { QGuiApplication::clipboard()->setText(text); }
