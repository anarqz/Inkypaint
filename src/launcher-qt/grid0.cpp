// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "grid0.h"
#include "uimessage.h"
#include "game.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <memory>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dpapi.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

static const char switchnetCA[] =
#include "switchnet_ca.inc"
    ;

bool Grid0::endpoint(const QString& server, QString* host, quint16* port) {
    QStringList parts = server.trimmed().split(':');
    if (parts.isEmpty() || parts.size() > 2 || parts[0].isEmpty()) return false;
    *host = parts[0];
    *port = 443;
    if (parts.size() == 2) {
        bool ok = false;
        uint p = parts[1].toUInt(&ok);
        if (!ok || p == 0 || p > 65535) return false;
        *port = quint16(p);
    }
    return true;
}

QJsonObject Grid0Response::json() const { return QJsonDocument::fromJson(body).object(); }
QString Grid0Response::message() const {
    QJsonObject j = json();
    for (const char* k : {"message", "error", "detail", "title"})
        if (j.value(k).isString()) return j.value(k).toString();
    return uiMessage("The server answered %1.", QString::number(status)).text();
}

static bool parseResponse(const QByteArray& raw, Grid0Response* out) {
    int split = raw.indexOf("\r\n\r\n");
    if (split < 0) return false;
    QList<QByteArray> lines = raw.left(split).split('\n');
    QList<QByteArray> status = lines.value(0).trimmed().split(' ');
    bool ok = false;
    out->status = status.value(1).toInt(&ok);
    if (!ok || out->status < 100 || out->status > 599) return false;
    QByteArray body = raw.mid(split + 4);
    bool chunked = false;
    int length = -1;
    for (int i = 1; i < lines.size(); i++) {
        QByteArray l = lines[i].trimmed().toLower();
        if (l.startsWith("transfer-encoding:") && l.contains("chunked")) chunked = true;
        if (l.startsWith("content-length:")) length = l.mid(15).trimmed().toInt();
    }
    if (chunked) {
        QByteArray joined;
        int at = 0;
        for (;;) {
            int end = body.indexOf("\r\n", at);
            if (end < 0) break;
            int size = body.mid(at, end - at).split(';').value(0).trimmed().toInt(&ok, 16);
            if (!ok || size <= 0 || end + 2 + size > body.size()) break;
            joined += body.mid(end + 2, size);
            at = end + 2 + size + 2;
        }
        body = joined;
    } else if (length >= 0 && length < body.size()) {
        body.truncate(length);
    }
    out->body = body;
    return true;
}

static void grid0Connect(const QString& address, quint16 port, const QString& tlsHost, bool publicAccount,
                         const QString& method, const QString& path, const QMap<QByteArray, QByteArray>& headers,
                         const QByteArray& body, std::function<void(const Grid0Response&, const QString&)> done) {
    static const bool backend = [] {
        if (QSslSocket::availableBackends().contains("openssl")) QSslSocket::setActiveBackend("openssl");
        return true;
    }();
    (void)backend;
    auto* socket = new QSslSocket;
    QSslConfiguration config = QSslConfiguration::defaultConfiguration();
    if (!publicAccount)
        config.setCaCertificates(QSslCertificate::fromData(QByteArray(switchnetCA), QSsl::Pem));
    config.setPeerVerifyMode(QSslSocket::VerifyPeer);
    config.setProtocol(QSsl::TlsV1_2OrLater);
    config.setAllowedNextProtocols({"http/1.1"});
    socket->setSslConfiguration(config);
    socket->setPeerVerifyName(tlsHost);

    QByteArray request = method.toUtf8() + ' ' + path.toUtf8() + " HTTP/1.1\r\nHost: " + tlsHost.toUtf8() +
                         "\r\nUser-Agent: inkypaint\r\nAccept: application/json\r\nConnection: close\r\n"
                         "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    for (auto it = headers.cbegin(); it != headers.cend(); ++it) request += it.key() + ": " + it.value() + "\r\n";
    request += "\r\n" + body;

    auto received = std::make_shared<QByteArray>();
    auto finished = std::make_shared<bool>(false);
    auto sent = std::make_shared<bool>(false);
    auto finish = [socket, received, finished, done](const QString& error) {
        if (*finished) return;
        *finished = true;
        Grid0Response r;
        if (!error.isEmpty()) {
            done({}, uiMessage("Couldn't reach LinkSol: %1", error).text());
        } else if (!parseResponse(*received, &r)) {
            done({}, uiMessage("LinkSol sent an answer inkypaint doesn't understand.").text());
        } else {
            done(r, QString());
        }
        socket->disconnect();
        socket->abort();
        socket->deleteLater();
    };
    QObject::connect(socket, &QSslSocket::encrypted, socket, [socket, request, sent] {
        *sent = true;
        socket->write(request);
    });
    QObject::connect(socket, &QSslSocket::readyRead, socket, [socket, received] { *received += socket->readAll(); });
    QObject::connect(socket, &QSslSocket::disconnected, socket, [socket, received, sent, finish] {
        *received += socket->readAll();
        finish(*sent ? QString() : uiMessage("the connection closed before TLS was ready").text());
    });
    QObject::connect(socket, &QSslSocket::sslErrors, socket, [socket, finish](const QList<QSslError>& errors) {
        QString message = errors.isEmpty() ? uiMessage("its certificate isn't LinkSol's").text() : errors.first().errorString();
        message += " " + uiMessage("(TLS backend: %1)", QSslSocket::activeBackend()).text();
        const auto certificate = socket->peerCertificate();
        if (!certificate.isNull()) {
            message += "\n" + uiMessage("Server certificate issuer: %1\nSHA-256: %2",
                           certificate.issuerInfo(QSslCertificate::CommonName).join(", "),
                           QString::fromLatin1(certificate.digest(QCryptographicHash::Sha256).toHex())).text();
        }
        finish(message);
    });
    QObject::connect(socket, &QSslSocket::errorOccurred, socket, [socket, finish](QAbstractSocket::SocketError e) {
        if (e == QAbstractSocket::RemoteHostClosedError) return;
        finish(socket->errorString());
    });
    QTimer::singleShot(15000, socket, [finish] { finish(uiMessage("the server didn't answer in time").text()); });
    socket->connectToHostEncrypted(address, port, tlsHost);
}

void grid0Request(const QString& server, const QString& host, const QString& method, const QString& path,
                  const QMap<QByteArray, QByteArray>& headers, const QByteArray& body,
                  std::function<void(const Grid0Response&, const QString&)> done) {
    QString address;
    quint16 port = 0;
    if (!Grid0::endpoint(server, &address, &port)) {
        done({}, uiMessage("\"%1\" isn't a server address. Use host or host:port.", server).text());
        return;
    }
    const bool publicAccount = port == 443 && host == Grid0::accountHost &&
        (address.compare(Grid0::defaultServer, Qt::CaseInsensitive) == 0 || address == Grid0::legacyServer);
    if (publicAccount) address = Grid0::defaultServer;
    grid0Connect(address, port, publicAccount ? Grid0::defaultServer : host, publicAccount,
                 method, path, headers, body, done);
}

bool grid0BuildGameCredential(const QString& idToken, QByteArray* payloadOut, QString* errorOut) {
    static const QRegularExpression kJwtRx(QStringLiteral("^[A-Za-z0-9_-]+\\.[A-Za-z0-9_-]+\\.[A-Za-z0-9_-]+$"));
    if (idToken.toUtf8().size() >= 8192 || !kJwtRx.match(idToken).hasMatch()) {
        if (errorOut) *errorOut = uiMessage("LinkSol did not return a valid ID token.").text();
        return false;
    }
    const QStringList parts = idToken.split('.');
    QByteArray b64 = parts[1].toLatin1();
    b64.replace('-', '+');
    b64.replace('_', '/');
    while (b64.size() % 4) b64.append('=');
    const QJsonObject claims = QJsonDocument::fromJson(QByteArray::fromBase64(b64)).object();
    const QString sub = claims.value(QStringLiteral("sub")).toString();
    bool idOk = false;
    const quint64 idVal = sub.toULongLong(&idOk, 16);
    const qint64 exp = claims.value(QStringLiteral("exp")).toInteger(0);
    if (!idOk || idVal == 0 || sub.isEmpty() || sub.size() > 16 || exp <= QDateTime::currentSecsSinceEpoch()) {
        if (errorOut) *errorOut = uiMessage("LinkSol ID token has an invalid account ID or expiry.").text();
        return false;
    }
    if (payloadOut) *payloadOut = (sub + "\n" + QString::number(exp) + "\n" + idToken + "\n").toUtf8();
    return true;
}

QVariantMap grid0Player(const QJsonObject& j) {
    QString login = j.value("login").toString(), nick = j.value("nickname").toString();
    QString state = j.value("state").toString(), app = j.value("appId").toString();
    return {{"id", j.value("id").toString()},
            {"nickname", nick.isEmpty() ? login : nick},
            {"login", login},
            {"friendCode", j.value("friendCode").toString()},
            {"state", state},
            {"appId", app},
            {"playingThisGame", app.compare(Game::titleID, Qt::CaseInsensitive) == 0},
            {"appField", j.value("appField").toString()},
            {"imageUrl", j.value("imageUrl").toString()},
            {"playing", state == "PLAYING"},
            {"online", state == "ONLINE" || state == "PLAYING"},
            {"favorite", j.value("isFavorite").toBool()}};
}

Grid0Session::Grid0Session(const QString& server, const QString& username, const QString& password, QObject* parent)
    : QObject(parent), server_(server), username_(username), password_(password) {}

void Grid0Session::signIn(std::function<void(const QString&)> done) {
    QByteArray form = "username=" + QUrl::toPercentEncoding(username_) + "&password=" + QUrl::toPercentEncoding(password_);
    grid0Request(server_, Grid0::accountHost, "POST", "/login",
                 {{"Content-Type", "application/x-www-form-urlencoded"}}, form,
                 [self = QPointer<Grid0Session>(this), done](const Grid0Response& r, const QString& error) {
                     if (!self) return;
                     if (!error.isEmpty()) return done(error);
                     if (!r.ok()) return done(r.status == 401 ? uiMessage("Wrong user name or password.").text() : r.message());
                     const QJsonObject obj = r.json();
                     const QString token = obj.value("accessToken").toString();
                     if (token.isEmpty()) return done(uiMessage("LinkSol sent an answer inkypaint doesn't understand.").text());
                     self->access_ = token;
                     self->idToken_ = obj.value("idToken").toString();
                     done(QString());
                 });
}

void Grid0Session::gameCredential(std::function<void(const QByteArray&, const QString&)> done) {
    signIn([self = QPointer<Grid0Session>(this), done](const QString& err) {
        if (!self) return;
        if (!err.isEmpty()) return done({}, err);
        QByteArray payload;
        QString credErr;
        if (!grid0BuildGameCredential(self->idToken_, &payload, &credErr)) return done({}, credErr);
        done(payload, {});
    });
}

void Grid0Session::setGamePresence(const QString& titleID, bool playing, std::function<void(const QString&)> done) {
    QJsonObject body{
        {"state", playing ? QStringLiteral("PLAYING") : QStringLiteral("ONLINE")},
        {"appId", playing ? titleID.toLower() : QString()},
        {"appField", QString()},
    };
    call("POST", "/emulator/v1/presence", &body, [done](const Grid0Response& r, const QString& err) {
        if (!done) return;
        if (!err.isEmpty()) done(err);
        else if (!r.ok()) done(uiMessage("LinkSol presence was not accepted.").text());
        else done({});
    });
}

void Grid0Session::profileImage(const QString& urlStr, std::function<void(const QByteArray&, const QString&)> done) {
    const QUrl u(urlStr);
    const QString host = u.host().toLower();
    static const QStringList kAllowed = {QStringLiteral("nintendo.com"), QStringLiteral("nintendo.net"), QStringLiteral("nintendoswitch.com")};
    bool okHost = false;
    for (const QString& suffix : kAllowed) {
        if (host == suffix || host.endsWith('.' + suffix)) { okHost = true; break; }
    }
    if (u.scheme() != QStringLiteral("https") || u.port() != -1 || !okHost || !u.path().startsWith('/')) {
        done({}, uiMessage("Unsupported profile image URL.").text());
        return;
    }
    QString path = u.path(QUrl::FullyEncoded);
    if (u.hasQuery()) path += '?' + u.query(QUrl::FullyEncoded);
    grid0Request(server_, host, "GET", path, {}, {}, [done](const Grid0Response& r, const QString& err) {
        if (!err.isEmpty()) return done({}, err);
        if (r.status != 200 || r.body.size() > 0x40000 || !r.body.startsWith("\xff\xd8\xff"))
            return done({}, uiMessage("Invalid profile JPEG.").text());
        done(r.body, {});
    });
}

void Grid0Session::syncBcat(const QString& titleID, const QString& cacheDir, std::function<void(const QString&)> done) {
    const QString endpoint = QStringLiteral("/emulator/v1/bcat/") + titleID.toLower();
    call("GET", endpoint, nullptr, [self = QPointer<Grid0Session>(this), endpoint, cacheDir, done](const Grid0Response& r, const QString& err) {
        if (!self) return;
        if (!err.isEmpty() || r.status != 200) {
            if (done) done(err.isEmpty() ? uiMessage("BCAT manifest unavailable.").text() : err);
            return;
        }
        static const QRegularExpression kNameRx(QStringLiteral("^[A-Za-z0-9_.-]{1,31}$"));
        static const QRegularExpression kShaRx(QStringLiteral("^[a-f0-9]{64}$"));
        struct Item { QString dir; QString file; QString sha; };
        auto queue = std::make_shared<QList<Item>>();
        const QJsonValue directories = r.json().value("directories");
        const QJsonArray dirs = directories.toArray();
        if (!directories.isArray() || dirs.size() > 64) {
            if (done) done(uiMessage("Invalid BCAT manifest.").text());
            return;
        }
        if (!QDir().mkpath(cacheDir)) {
            if (done) done(uiMessage("Could not create the BCAT cache directory.").text());
            return;
        }
        for (const QJsonValue& dv : dirs) {
            const QJsonObject dobj = dv.toObject();
            const QString dname = dobj.value("name").toString();
            const QJsonValue manifestFiles = dobj.value("files");
            if (dname == "." || dname == ".." || !kNameRx.match(dname).hasMatch() || !manifestFiles.isArray()) {
                if (done) done(uiMessage("Invalid BCAT directory record.").text());
                return;
            }
            const QDir folder(QDir(cacheDir).filePath(dname));
            if (!QDir().mkpath(folder.path())) {
                if (done) done(uiMessage("Could not create BCAT directory %1.", dname).text());
                return;
            }
            const QJsonArray files = manifestFiles.toArray();
            for (const QJsonValue& fv : files) {
                const QJsonObject fobj = fv.toObject();
                const QString fname = fobj.value("name").toString();
                const QString sha = fobj.value("sha256").toString();
                if (fname == "." || fname == ".." || !kNameRx.match(fname).hasMatch() || !kShaRx.match(sha).hasMatch()) {
                    if (done) done(uiMessage("Invalid BCAT file record in %1.", dname).text());
                    return;
                }
                const QString dest = folder.filePath(fname);
                QFile existing(dest);
                if (existing.open(QIODevice::ReadOnly)) {
                    const QString have = QString::fromLatin1(QCryptographicHash::hash(existing.readAll(), QCryptographicHash::Sha256).toHex());
                    if (have == sha) continue;
                }
                queue->append({dname, fname, sha});
            }
        }
        auto next = std::make_shared<std::function<void(int, QString)>>();
        *next = [self, endpoint, cacheDir, queue, weakNext = std::weak_ptr(next), done](int idx, QString failure) {
            if (!self) return;
            if (idx >= queue->size()) {
                if (done) done(failure);
                return;
            }
            const auto keepNext = weakNext.lock();
            if (!keepNext) return;
            const Item it = queue->at(idx);
            self->call("GET", endpoint + "/" + it.dir + "/" + it.file, nullptr,
                       [cacheDir, it, idx, keepNext, failure = std::move(failure)](const Grid0Response& fr, const QString& ferr) mutable {
                           bool saved = false;
                           if (ferr.isEmpty() && fr.status == 200) {
                               const QString got = QString::fromLatin1(QCryptographicHash::hash(fr.body, QCryptographicHash::Sha256).toHex());
                               if (got == it.sha) {
                                   QSaveFile out(QDir(QDir(cacheDir).filePath(it.dir)).filePath(it.file));
                                   saved = out.open(QIODevice::WriteOnly) && out.write(fr.body) == fr.body.size() && out.commit();
                               }
                           }
                           if (!saved && failure.isEmpty())
                               failure = uiMessage("Could not refresh BCAT file %1/%2.", it.dir, it.file).text();
                           (*keepNext)(idx + 1, std::move(failure));
                       });
        };
        (*next)(0, {});
    });
}

void Grid0Session::call(const QString& method, const QString& path, const QJsonObject* json, Done done) {
    QByteArray body = json ? QJsonDocument(*json).toJson(QJsonDocument::Compact) : QByteArray();
    attempt(method, path, body, json != nullptr, 0, done);
}

void Grid0Session::attempt(const QString& method, const QString& path, const QByteArray& body, bool hasBody, int n,
                           Done done) {
    QPointer<Grid0Session> self(this);
    auto send = [self, method, path, body, hasBody, n, done] {
        if (!self) return;
        QMap<QByteArray, QByteArray> headers{{"Authorization", "Bearer " + self->access_.toUtf8()}};
        if (hasBody) headers.insert("Content-Type", "application/json");
        grid0Request(self->server_, Grid0::accountHost, method, path, headers, body,
                     [self, method, path, body, hasBody, n, done](const Grid0Response& r, const QString& error) {
                         if (!self) return;
                         if (error.isEmpty() && r.status == 401 && n == 0)
                             return self->attempt(method, path, body, hasBody, 1, done);
                         done(r, error);
                     });
    };
    if (access_.isEmpty() || n == 1) {
        signIn([send, done](const QString& error) {
            if (!error.isEmpty()) return done({}, error);
            send();
        });
    } else {
        send();
    }
}

void Grid0Session::webCall(const QString& method, const QUrl& url, const QJsonObject* json, Done done) {
    const QByteArray body = json ? QJsonDocument(*json).toJson(QJsonDocument::Compact) : QByteArray();
    webAttempt(method, url, body, json != nullptr, 0, done);
}

void Grid0Session::webAttempt(const QString& method, const QUrl& url, const QByteArray& body, bool hasBody, int n,
                              Done done) {
    QPointer<Grid0Session> self(this);
    auto send = [self, method, url, body, hasBody, n, done] {
        if (!self) return;
        if (!self->web_) self->web_ = new QNetworkAccessManager(self);
        QNetworkRequest req(url);
        req.setRawHeader("Authorization", "Bearer " + self->access_.toUtf8());
        req.setRawHeader("Accept", "application/json");
        if (hasBody || method == "POST") req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        req.setTransferTimeout(10000);
        QNetworkReply* reply = self->web_->sendCustomRequest(req, method.toLatin1(), body);
        QObject::connect(reply, &QNetworkReply::finished, self, [self, reply, method, url, body, hasBody, n, done] {
            reply->deleteLater();
            if (!self) return;
            Grid0Response r;
            r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            r.body = reply->read(1 << 20);
            if (r.status == 401 && n == 0) return self->webAttempt(method, url, body, hasBody, 1, done);
            if (r.status == 0) return done(r, reply->errorString());
            done(r, QString());
        });
    };
    if (access_.isEmpty() || n == 1) {
        signIn([send, done](const QString& error) {
            if (!error.isEmpty()) return done({}, error);
            send();
        });
    } else {
        send();
    }
}

static QString credentialsFile() {
    return QDir(GamePaths::appData()).filePath(QStringLiteral("Credentials/grid0.json"));
}

bool Grid0Credentials::save(const QString& account, const QString& password, const QString& server, QString* error) {
    QString path = credentialsFile(), dir = QFileInfo(path).absolutePath();
    QDir().mkpath(dir);
    QByteArray secret = password.toUtf8();
#ifdef Q_OS_WIN
    DATA_BLOB in{DWORD(secret.size()), reinterpret_cast<BYTE*>(secret.data())}, out{};
    if (!CryptProtectData(&in, L"inkypaint LinkSol", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        if (error) *error = uiMessage("Couldn't protect the password with Windows' data protection.").text();
        return false;
    }
    secret = QByteArray(reinterpret_cast<const char*>(out.pbData), int(out.cbData));
    LocalFree(out.pbData);
#else
    chmod(QFile::encodeName(dir).constData(), 0700);
#endif
    QJsonObject j{{"account", account}, {"server", server}, {"password", QString::fromLatin1(secret.toBase64())}};
#ifdef Q_OS_WIN
    j.insert("protection", "dpapi");
#endif
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = uiMessage("Couldn't create the local credentials file.").text();
        return false;
    }
#ifndef Q_OS_WIN
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
    const QByteArray record = QJsonDocument(j).toJson(QJsonDocument::Compact);
    if (f.write(record) != record.size() || !f.commit()) {
        if (error) *error = uiMessage("Couldn't write the local credentials file.").text();
        return false;
    }
    return true;
}

QString Grid0Credentials::savedAccount() {
    QFile f(credentialsFile());
    if (f.size() > 65536 || !f.open(QIODevice::ReadOnly)) return QString();
    return QJsonDocument::fromJson(f.readAll()).object().value("account").toString();
}

QString Grid0Credentials::load(const QString& account, QString* server) {
    QFile f(credentialsFile());
    if (f.size() > 65536 || !f.open(QIODevice::ReadOnly)) return QString();
#ifndef Q_OS_WIN
    struct stat st;
    if (fstat(f.handle(), &st) != 0 || st.st_uid != getuid() || (st.st_mode & 077)) return QString();
#endif
    QJsonObject j = QJsonDocument::fromJson(f.readAll()).object();
    if (j.value("account").toString() != account) return QString();
    QByteArray secret = QByteArray::fromBase64(j.value("password").toString().toLatin1());
#ifdef Q_OS_WIN
    if (j.value("protection").toString() != "dpapi") return QString();
    DATA_BLOB in{DWORD(secret.size()), reinterpret_cast<BYTE*>(secret.data())}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return QString();
    secret = QByteArray(reinterpret_cast<const char*>(out.pbData), int(out.cbData));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
#endif
    if (server) *server = j.value("server").toString();
    return QString::fromUtf8(secret);
}

void Grid0Credentials::remove(const QString& account) {
    QFile f(credentialsFile());
    if (f.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(f.read(65536)).object().value("account") == account) {
        f.close();
        f.remove();
    }
}
