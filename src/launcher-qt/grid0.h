// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <functional>

/// LinkSol client for the nxnative Windows Qt launcher.
/// Launcher requests for the default server use the public account endpoint.
/// Custom servers use the console hostname and the SwitchNet Local CA.
namespace Grid0 {
inline const QString defaultServer = QStringLiteral("login.doughston.dev");
inline const QString legacyServer = QStringLiteral("89.168.58.206");
inline const QString accountHost = QStringLiteral("e0d67c509fb203858ebcb2fe3f88c2aa.baas.nintendo.com");
inline const QString gameBuild = QStringLiteral("90550D9101B015325E1A1C2D4195ADB462422D52");
inline const QStringList supportedBuilds = {
    QStringLiteral("90550D9101B015325E1A1C2D4195ADB462422D52"), // Splatoon 3 12.0.1 (v2883584)
    QStringLiteral("28C4287AEE36F7499DA60F3E68B54C70DA382D75"), // Splatoon 3 11.3.0 (v2752512)
};
bool endpoint(const QString& server, QString* host, quint16* port);
}

struct Grid0Response {
    int status = 0;
    QByteArray body;
    bool ok() const { return status >= 200 && status < 300; }
    QJsonObject json() const;
    QString message() const;
};

void grid0Request(const QString& server, const QString& host, const QString& method, const QString& path,
                  const QMap<QByteArray, QByteArray>& headers, const QByteArray& body,
                  std::function<void(const Grid0Response&, const QString& error)> done);

/// Builds the 3-line nxnative stdin credential payload ("<hex_id>\n<exp>\n<jwt>\n") from an idToken JWT.
bool grid0BuildGameCredential(const QString& idToken, QByteArray* payloadOut, QString* errorOut = nullptr);

QVariantMap grid0Player(const QJsonObject& json);

class QNetworkAccessManager;

class Grid0Session : public QObject {
    Q_OBJECT
public:
    Grid0Session(const QString& server, const QString& username, const QString& password, QObject* parent = nullptr);
    using Done = std::function<void(const Grid0Response&, const QString& error)>;

    void signIn(std::function<void(const QString& error)> done);
    void call(const QString& method, const QString& path, const QJsonObject* json, Done done);
    /// Refreshes sign-in and produces the 3-line nxnative stdin credential payload.
    void gameCredential(std::function<void(const QByteArray& payload, const QString& error)> done);
    /// Publishes PLAYING / ONLINE presence to LinkSol.
    void setGamePresence(const QString& titleID, bool playing, std::function<void(const QString& error)> done = {});
    /// Downloads a friend's JPEG avatar from the SwitchNet/Nintendo image host.
    void profileImage(const QString& url, std::function<void(const QByteArray& jpeg, const QString& error)> done);
    /// Syncs BCAT manifest & files (with SHA-256 verification) into cacheDir.
    void syncBcat(const QString& titleID, const QString& cacheDir, std::function<void(const QString& error)> done);

    /// Calls the LinkSol website (a normal public HTTPS site, not the account
    /// host) with this session's BaaS access token as a bearer, signing in
    /// first when there is none and once more on a 401, like call().
    void webCall(const QString& method, const QUrl& url, const QJsonObject* json, Done done);

    QString server() const { return server_; }
    QString username() const { return username_; }

private:
    void webAttempt(const QString& method, const QUrl& url, const QByteArray& body, bool hasBody, int n, Done done);
    void attempt(const QString& method, const QString& path, const QByteArray& body, bool hasBody, int n, Done done);
    QString server_, username_, password_, access_, idToken_;
    QNetworkAccessManager* web_ = nullptr;
};

namespace Grid0Credentials {
QString savedAccount();
bool save(const QString& account, const QString& password, const QString& server, QString* error);
QString load(const QString& account, QString* server = nullptr);
void remove(const QString& account);
}
