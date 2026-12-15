// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "grid0patches.h"
#include "grid0.h"
#include "ed25519.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <memory>

static const QString patchesBase = "https://linksol.doughston.dev/linksolplus/patches/";
static const QByteArray patchesKey = QByteArray::fromBase64("QyKjQfUI/DrycGMdWCEmrCYc0kGRvz+1ZPOmjsZnWG0=");
static const QString prefix = "grid0plus-";

static QString activeBuild(const GamePaths& p) {
    const QString detected = p.detectedBuildId();
    return Grid0::supportedBuilds.contains(detected) ? detected : Grid0::gameBuild;
}
static QString sha256(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

Grid0Patches::Grid0Patches(QObject* parent) : QObject(parent) {}

bool Grid0Patches::installed(const GamePaths& paths) {
    const QString bid = activeBuild(paths);
    for (const QString& m : QDir(paths.modsDir()).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (m.startsWith(prefix) &&
            QFileInfo(QDir(paths.modsDir()).filePath(m + "/exefs/" + bid + ".ips")).isFile())
            return true;
    }
    return false;
}

bool Grid0Patches::compiledIn(const GamePaths& paths) {
    QFile stamp(QDir(paths.linkedDir()).filePath(QStringLiteral("grid0-patches.stamp")));
    return stamp.open(QIODevice::ReadOnly) && !stamp.readAll().trimmed().isEmpty();
}

bool Grid0Patches::needsRecompile(const GamePaths& paths) const {
    return installed(paths) && (QSettings().value("grid0PatchesChanged").toBool() || !compiledIn(paths));
}

void Grid0Patches::setChanged(bool on) {
    QSettings().setValue("grid0PatchesChanged", on);
    emit changed();
}

void Grid0Patches::recompiled() { setChanged(false); }

void Grid0Patches::fail(const UiMessage& why) {
    status_ = "failed";
    failure_ = why;
    emit changed();
}

void Grid0Patches::get(const QString& url, std::function<void(const QByteArray&, const QString&)> done) {
    QNetworkRequest request{QUrl(url)};
    request.setHeader(QNetworkRequest::UserAgentHeader, "inkypaint");
    request.setTransferTimeout(30000);
    QNetworkReply* reply = net_.get(request);
    connect(reply, &QNetworkReply::finished, this, [reply, done] {
        reply->deleteLater();
        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status != 200)
            return done({}, status ? tr("Server answered %1").arg(status) : reply->errorString());
        done(reply->readAll(), QString());
    });
}

namespace {
struct Entry { QString path, sha; };

QString gameModDestination(const QString& path) {
    static const QRegularExpression safe(R"(\A(?:romfs|exefs)/[A-Za-z0-9_. -]+(?:/[A-Za-z0-9_. -]+)*\z)");
    if (path.size() > 240 || !safe.match(path).hasMatch()) return {};
    for (const auto& part : path.split('/'))
        if (part.startsWith('.') || part.endsWith('.') || part.endsWith(' ')) return {};
    return path;
}

bool hasSymlink(const QString& root, const QString& relative) {
    if (QFileInfo(root).isSymLink()) return true;
    QString current = root;
    for (const auto& part : relative.split('/')) {
        current = QDir(current).filePath(part);
        if (QFileInfo(current).isSymLink()) return true;
    }
    return false;
}
}

void Grid0Patches::update(const GamePaths& paths) {
    if (status_ == "checking") return;
    failure_.clear();
    status_ = "checking";
    emit changed();
    get(patchesBase + "manifest.json", [this, paths](const QByteArray& manifest, const QString& error) {
        if (!error.isEmpty()) return fail(uiMessage("Couldn't reach LinkSol's patches: %1", error));
        get(patchesBase + "manifest.json.sig", [this, paths, manifest](const QByteArray& signature, const QString& error) {
            if (!error.isEmpty()) return fail(uiMessage("Couldn't read the LinkSol manifest signature: %1", error));
            const auto decoded = QByteArray::fromBase64(signature.trimmed(), QByteArray::AbortOnBase64DecodingErrors);
            if (!ed25519Verify(manifest, decoded, patchesKey))
                return fail(uiMessage("The LinkSol manifest signature could not be verified."));

            const QJsonObject root = QJsonDocument::fromJson(manifest).object();
            const int serial = root.value("serial").toInt();
            if (serial <= 0) return fail(uiMessage("The LinkSol manifest has no valid serial."));
            const QString tag = QStringLiteral("patches-%1").arg(serial);
            static const QRegularExpression safePatch(R"(\Aexefs_patches/([A-Za-z0-9_-][A-Za-z0-9_.-]*)/([A-Fa-f0-9]+)\.ips\z)");
            static const QRegularExpression safeId(R"(\A[A-Za-z0-9_-]+\z)");
            static const QRegularExpression hex64(R"(\A[a-f0-9]{64}\z)");
            auto entries = std::make_shared<QList<Entry>>();
            QSet<QString> wantedDirs;
            QSet<QString> wantedFiles;
            const QString directory = paths.modsDir();
            const auto add = [&](const QString& mod, const QString& path, const QString& sha) {
                const QString relative = prefix + mod + "/" + path;
                const QString key = relative.toCaseFolded();
                if (!hex64.match(sha).hasMatch() || wantedFiles.contains(key) || hasSymlink(directory, relative))
                    return false;
                wantedFiles.insert(key);
                wantedDirs.insert(prefix + mod);
                entries->append({relative, sha});
                return true;
            };
            for (const QJsonValue& v : root.value("patches").toArray()) {
                const QJsonObject p = v.toObject();
                if (!p.value("targets").toArray().contains(QJsonValue("emulator"))) continue;
                const QString title = p.value("title_id").toString();
                if (!title.isEmpty() && title.compare(paths.titleID, Qt::CaseInsensitive) != 0) continue;
                const auto match = safePatch.match(p.value("dest").toString());
                if (!match.hasMatch()) return fail(uiMessage("The LinkSol manifest contains an invalid patch path."));
                const QString build = match.captured(2).toUpper();
                if (Grid0::supportedBuilds.contains(build) &&
                    !add(match.captured(1), "exefs/" + build + ".ips", p.value("sha256").toString()))
                    return fail(uiMessage("The LinkSol manifest contains an invalid or duplicate patch."));
            }
            if (entries->isEmpty()) return fail(uiMessage("The LinkSol manifest has no patches for Splatoon 3 12.0.1 or 11.3.0."));

            for (const QJsonValue& v : root.value("mods").toArray()) {
                const QJsonObject mod = v.toObject();
                if (!mod.value("targets").toArray().contains(QJsonValue("emulator")) ||
                    mod.value("title_id").toString().compare(paths.titleID, Qt::CaseInsensitive) != 0)
                    continue;
                const auto builds = mod.value("build_ids").toArray();
                if (!builds.isEmpty() && !builds.contains(QJsonValue(activeBuild(paths)))) continue;
                const QString id = mod.value("id").toString();
                if (!safeId.match(id).hasMatch()) return fail(uiMessage("The LinkSol manifest contains an invalid mod name."));
                for (const QJsonValue& fv : mod.value("files").toArray()) {
                    const QJsonObject file = fv.toObject();
                    const QString dest = gameModDestination(file.value("dest").toString());
                    if (dest.isEmpty() || !add(id, dest, file.value("sha256").toString()))
                        return fail(uiMessage("The LinkSol manifest contains an invalid or duplicate mod file."));
                }
            }

            auto downloaded = std::make_shared<QList<QPair<Entry, QByteArray>>>();
            auto next = std::make_shared<std::function<void(qsizetype)>>();
            const std::weak_ptr<std::function<void(qsizetype)>> weakNext = next;
            *next = [this, directory, tag, entries, wantedDirs, downloaded, weakNext](qsizetype i) {
                for (; i < entries->size(); ++i) {
                    const Entry e = entries->at(i);
                    QFile have(QDir(directory).filePath(e.path));
                    if (have.open(QIODevice::ReadOnly) && sha256(have.readAll()) == e.sha) continue;
                    auto resume = weakNext.lock();
                    get(patchesBase + "files/" + e.sha, [this, e, i, downloaded, resume](const QByteArray& data, const QString& error) {
                        if (!error.isEmpty()) return fail(uiMessage("Couldn't download %1: %2", e.path, error));
                        if (sha256(data) != e.sha) return fail(uiMessage("%1 does not match the signed manifest.", e.path));
                        downloaded->append({e, data});
                        (*resume)(i + 1);
                    });
                    return;
                }
                if (!downloaded->isEmpty()) QSettings().setValue("grid0PatchesChanged", true);
                for (const auto& d : *downloaded) {
                    const QString path = QDir(directory).filePath(d.first.path);
                    if (hasSymlink(directory, d.first.path) || !QDir().mkpath(QFileInfo(path).absolutePath()))
                        return fail(uiMessage("Couldn't create the folder for %1.", d.first.path));
                    QSaveFile f(path);
                    if (!f.open(QIODevice::WriteOnly) || f.write(d.second) != d.second.size() || !f.commit())
                        return fail(uiMessage("Couldn't write %1.", d.first.path));
                }
                for (const QString& m : QDir(directory).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
                    if (!m.startsWith(prefix) || wantedDirs.contains(m)) continue;
                    QSettings().setValue("grid0PatchesChanged", true);
                    if (!QDir(QDir(directory).filePath(m)).removeRecursively())
                        return fail(uiMessage("Couldn't remove the obsolete LinkSol mod %1.", m));
                }
                status_ = "current";
                tag_ = tag;
                emit changed();
            };
            (*next)(0);
        });
    });
}
