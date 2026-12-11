// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "linksolpatches.h"
#include "ed25519.h"
#include "linksol.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <memory>

// The Ed25519 key (32 bytes, base64) every patch manifest is signed with. It is the public half of
// `switchnetctl patches keygen` on the LinkSol server. Changing the key means a new launcher release.
static const char* patchesPubKeyB64 = "QyKjQfUI/DrycGMdWCEmrCYc0kGRvz+1ZPOmjsZnWG0=";

static const QString prefix = "linksolplus-";

static QString patchesBaseUrl() {
    QString host = QSettings().value("linksolServer", LinkSol::defaultServer).toString().trimmed();
    if (host.isEmpty()) host = LinkSol::defaultServer;
    // The real server serves the set on its public certificate. Any other server (a dev server) uses
    // the toolbox port, whose certificate comes from the private CA.
    if (host == LinkSol::defaultServer) return QStringLiteral("https://linksol.doughston.dev/linksolplus/patches/");
    return QStringLiteral("https://%1:8443/linksolplus/patches/").arg(host);
}

static QString modsFolder(const GamePaths& p) { return QDir(p.gameDir()).filePath(p.titleID + "_data/mods"); }
static QString sha256(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

static bool verifySignature(const QByteArray& manifest, const QByteArray& sigB64) {
    return ed25519Verify(manifest, QByteArray::fromBase64(sigB64.trimmed()), QByteArray::fromBase64(patchesPubKeyB64));
}

LinkSolPatches::LinkSolPatches(QObject* parent) : QObject(parent) {}

bool LinkSolPatches::installed(const GamePaths& paths) {
    for (const QString& m : QDir(modsFolder(paths)).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (m.startsWith(prefix)) return true;
    return false;
}
bool LinkSolPatches::compiledIn(const GamePaths& paths) {
    QFile stamp(QDir(paths.gameDir()).filePath(paths.titleID + ".abi"));
    return stamp.open(QIODevice::ReadOnly) && stamp.readAll().contains(" mods ");
}
bool LinkSolPatches::needsRecompile(const GamePaths& paths) const {
    return installed(paths) && (QSettings().value("linksolPatchesChanged").toBool() || !compiledIn(paths));
}
void LinkSolPatches::setChanged(bool on) {
    QSettings().setValue("linksolPatchesChanged", on);
    emit changed();
}
void LinkSolPatches::recompiled() { setChanged(false); }

void LinkSolPatches::fail(const QString& why) {
    status_ = "failed";
    failure_ = why;
    emit changed();
}

void LinkSolPatches::get(const QString& url, std::function<void(const QByteArray&, const QString&)> done) {
    QNetworkRequest request{QUrl(url)};
    request.setHeader(QNetworkRequest::UserAgentHeader, "inkypaint");
    request.setTransferTimeout(30000);
    QNetworkReply* reply = net_.get(request);
    connect(reply, &QNetworkReply::finished, this, [reply, done] {
        reply->deleteLater();
        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status != 200)
            return done({}, status ? tr("LinkSol server answered %1").arg(status) : reply->errorString());
        done(reply->readAll(), QString());
    });
}

namespace {
struct WantedFile {
    QString modDir;  // e.g. "linksolplus-s3certpin_bypass" or "linksolplus-dialogs"
    QString relPath; // e.g. "exefs/28C4...ips" or "romfs/Mals/EUen.Product.c00.sarc.zs"
    QString sha;
};
}

static bool validModDest(const QString& dest) {
    if (dest.isEmpty() || dest.size() > 240 || dest.startsWith('/') || dest.contains('\\')) return false;
    QStringList segs = dest.split('/');
    if (segs.size() < 2) return false;
    if (segs[0] != "romfs" && segs[0] != "exefs" && segs[0] != "cheats") return false;
    for (const QString& s : segs)
        if (s.isEmpty() || s == "." || s == ".." || s.startsWith('.')) return false;
    return true;
}

void LinkSolPatches::update(const GamePaths& paths) {
    if (paths.raiders()) return fail(tr("This patch release supports Splatoon 3 only."));
    if (status_ == "checking") return;
    status_ = "checking";
    emit changed();

    const QString base = patchesBaseUrl();
    get(base + "manifest.json", [this, paths, base](const QByteArray& manifestData, const QString& error) {
        if (!error.isEmpty()) return fail(tr("Couldn't reach LinkSol's patches: %1").arg(error));
        get(base + "manifest.json.sig", [this, paths, base, manifestData](const QByteArray& sigData, const QString& sigErr) {
            if (!sigErr.isEmpty()) return fail(tr("Couldn't read the LinkSol manifest signature: %1").arg(sigErr));
            if (!verifySignature(manifestData, sigData))
                return fail(tr("The LinkSol manifest signature could not be verified."));

            QJsonObject root = QJsonDocument::fromJson(manifestData).object();
            int serial = root.value("serial").toInt(-1);
            if (serial <= 0) return fail(tr("The LinkSol manifest has no valid serial."));
            QString tag = QStringLiteral("patches-%1").arg(serial);

            static const QRegularExpression safePatch("^exefs_patches/([A-Za-z0-9_-][A-Za-z0-9_.-]*)/([A-Fa-f0-9]+)\\.ips$");
            static const QRegularExpression hex64("^[a-f0-9]{64}$");
            auto entries = std::make_shared<QList<WantedFile>>();

            for (const QJsonValue& v : root.value("patches").toArray()) {
                QJsonObject p = v.toObject();
                if (!p.value("targets").toArray().contains(QJsonValue("emulator"))) continue;
                QString tid = p.value("title_id").toString().toUpper();
                if (!tid.isEmpty() && tid != paths.titleID.toUpper()) continue;
                QString dest = p.value("dest").toString(), sha = p.value("sha256").toString();
                QRegularExpressionMatch m = safePatch.match(dest);
                if (!m.hasMatch() || !hex64.match(sha).hasMatch())
                    return fail(tr("The LinkSol manifest has an entry inkypaint can't trust."));
                if (m.captured(2).toUpper() == LinkSol::gameBuild)
                    entries->append({prefix + m.captured(1), "exefs/" + LinkSol::gameBuild + ".ips", sha});
            }

            for (const QJsonValue& v : root.value("mods").toArray()) {
                QJsonObject mod = v.toObject();
                if (!mod.value("targets").toArray().contains(QJsonValue("emulator"))) continue;
                if (mod.value("title_id").toString().toUpper() != paths.titleID.toUpper()) continue;
                QJsonArray builds = mod.value("build_ids").toArray();
                if (!builds.isEmpty()) {
                    bool matchBuild = false;
                    for (const QJsonValue& b : builds)
                        if (b.toString().toUpper() == LinkSol::gameBuild) matchBuild = true;
                    if (!matchBuild) continue;
                }
                QString modId = mod.value("id").toString();
                if (modId.isEmpty() || modId.contains('/') || modId.contains(".."))
                    return fail(tr("The LinkSol manifest has an invalid mod id."));
                for (const QJsonValue& fv : mod.value("files").toArray()) {
                    QJsonObject f = fv.toObject();
                    QString dest = f.value("dest").toString(), sha = f.value("sha256").toString();
                    if (!validModDest(dest) || !hex64.match(sha).hasMatch())
                        return fail(tr("The LinkSol manifest has a mod file inkypaint can't trust."));
                    entries->append({prefix + modId, dest, sha});
                }
            }

            if (entries->isEmpty()) return fail(tr("The newest LinkSol release has no patches for 12.0.1."));

            auto downloaded = std::make_shared<QList<QPair<WantedFile, QByteArray>>>();
            auto next = std::make_shared<std::function<void(int)>>();
            *next = [this, paths, tag, base, entries, downloaded, next](int i) {
                if (i == entries->size()) {
                    for (const auto& d : *downloaded) {
                        QString path = QDir(modsFolder(paths)).filePath(d.first.modDir + "/" + d.first.relPath);
                        QDir().mkpath(QFileInfo(path).absolutePath());
                        QSaveFile f(path);
                        if (!f.open(QIODevice::WriteOnly) || f.write(d.second) < 0 || !f.commit())
                            return fail(tr("Couldn't write %1.").arg(d.first.relPath));
                    }
                    QSet<QString> wantedDirs;
                    for (const WantedFile& e : *entries) wantedDirs.insert(e.modDir);
                    bool removed = false;
                    for (const QString& m : QDir(modsFolder(paths)).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
                        if (m.startsWith(prefix) && !wantedDirs.contains(m))
                            removed = QDir(QDir(modsFolder(paths)).filePath(m)).removeRecursively() || removed;
                    if (!downloaded->isEmpty() || removed) QSettings().setValue("linksolPatchesChanged", true);
                    status_ = "current";
                    tag_ = tag;
                    emit changed();
                    *next = nullptr;
                    return;
                }
                const WantedFile e = entries->at(i);
                QString path = QDir(modsFolder(paths)).filePath(e.modDir + "/" + e.relPath);
                QFile have(path);
                if (have.open(QIODevice::ReadOnly) && sha256(have.readAll()) == e.sha) return (*next)(i + 1);
                get(base + "files/" + e.sha, [this, e, i, downloaded, next](const QByteArray& data, const QString& error) {
                    if (!error.isEmpty() || sha256(data) != e.sha)
                        return fail(tr("%1 doesn't match the manifest. Nothing was changed.").arg(e.relPath));
                    downloaded->append({e, data});
                    (*next)(i + 1);
                });
            };
            (*next)(0);
        });
    });
}
