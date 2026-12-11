// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <functional>

/// LinkSol, the community's replacement for the console's servers (the Mac launcher's LinkSol.swift). The launcher signs
/// in there and manages the account's friends; the game does the same through the runtime
/// (src/nx/hle/services/network/linksol.c), with the password the launcher hands it when it starts.
///
/// Launcher requests for the default server use the public account endpoint.
/// Custom servers use the console hostname and the SwitchNet Local CA.
namespace LinkSol {
inline const QString defaultServer = QStringLiteral("login.doughston.dev");
inline const QString legacyServer = QStringLiteral("89.168.58.206");
inline const QString accountHost = QStringLiteral("e0d67c509fb203858ebcb2fe3f88c2aa.baas.nintendo.com");
inline const QString gameBuild = QStringLiteral("90550D9101B015325E1A1C2D4195ADB462422D52"); // 12.0.1's build ID
/// "host" or "host:port" (443 without one); false for anything else
bool endpoint(const QString& server, QString* host, quint16* port);
}

struct LinkSolResponse {
    int status = 0;
    QByteArray body;
    bool ok() const { return status >= 200 && status < 300; }
    QJsonObject json() const;
    QString message() const; // what the server says went wrong, for the player
};

/// One HTTP/1.1 request on a connection of its own (Connection: close). done gets the response, or an error text
void linksolRequest(const QString& server, const QString& host, const QString& method, const QString& path,
                  const QMap<QByteArray, QByteArray>& headers, const QByteArray& body,
                  std::function<void(const LinkSolResponse&, const QString& error)> done);

/// A LinkSol player: the account signed in, a friend, or the other side of a request
QVariantMap linksolPlayer(const QJsonObject& json);

/// The account's session: its sign-in and the emulator API (/emulator/v1/...) with the access token it gave
class LinkSolSession : public QObject {
    Q_OBJECT
public:
    LinkSolSession(const QString& server, const QString& username, const QString& password, QObject* parent = nullptr);
    using Done = std::function<void(const LinkSolResponse&, const QString& error)>;
    /// POST /login with the user name and password, form encoded: the access token for the API
    void signIn(std::function<void(const QString& error)> done);
    /// A request to the API, signing in first, and again once when the token has expired
    void call(const QString& method, const QString& path, const QJsonObject* json, Done done);
    QString server() const { return server_; }
    QString username() const { return username_; }

private:
    void attempt(const QString& method, const QString& path, const QByteArray& body, bool hasBody, int n, Done done);
    QString server_, username_, password_, access_;
};

/// The password LinkSol signs in with, kept for the game: protected with DPAPI on Windows (for this Windows user alone),
/// an owner-only file elsewhere, in the app's data folder
namespace LinkSolCredentials {
QString savedAccount();
bool save(const QString& account, const QString& password, QString* error);
QString load(const QString& account);
void remove(const QString& account);
}
