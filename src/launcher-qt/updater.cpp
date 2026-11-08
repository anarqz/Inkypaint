// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "updater.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTimer>
#include <QUrl>

static const char* const releaseApi = "https://git.doughston.dev/api/v1/repos/GRID0-net/Inkypaint/releases/latest";
static const char* const releasePage = "https://git.doughston.dev/GRID0-net/Inkypaint/releases";

namespace UpdateLogic {

static void split(const QString& tag, QList<int>* core, QString* pre) {
    QString t = tag.trimmed();
    if (t.startsWith('v') || t.startsWith('V')) t = t.mid(1);
    int dash = t.indexOf('-');
    *pre = dash < 0 ? QString() : t.mid(dash + 1);
    for (const QString& part : t.left(dash < 0 ? -1 : dash).split('.')) core->append(part.toInt());
}

bool newer(const QString& tag, const QString& current) {
    QList<int> a, b;
    QString preA, preB;
    split(tag, &a, &preA);
    split(current, &b, &preB);
    for (int i = 0; i < qMax(a.size(), b.size()); i++) {
        int x = i < a.size() ? a[i] : 0, y = i < b.size() ? b[i] : 0;
        if (x != y) return x > y;
    }
    return preA.isEmpty() && !preB.isEmpty(); // 0.3.0 is newer than 0.3.0-rc1
}

Release parseRelease(const QByteArray& json) {
    Release r;
    QJsonObject o = QJsonDocument::fromJson(json).object();
    if (o.value("draft").toBool() || o.value("prerelease").toBool()) return r;
    r.tag = o.value("tag_name").toString();
    r.page = o.value("html_url").toString();
    r.notes = o.value("body").toString();
    for (const QJsonValue& v : o.value("assets").toArray()) {
        QJsonObject a = v.toObject();
        r.assets.append({a.value("name").toString(), a.value("browser_download_url").toString()});
    }
    return r;
}

QString packageEnding() {
    if (QSysInfo::currentCpuArchitecture() != "x86_64") return {};
#if defined(Q_OS_WIN)
    return "windows-x86_64.zip";
#elif defined(Q_OS_LINUX)
    return "linux-x86_64.tar.gz";
#else
    return {};
#endif
}

Asset packageAsset(const Release& release, const QString& ending) {
    if (ending.isEmpty()) return {};
    for (const Asset& a : release.assets)
        if (a.name.endsWith(ending) && !a.url.isEmpty()) return a;
    return {};
}

Asset checksumAsset(const Release& release) {
    for (const Asset& a : release.assets)
        if (a.name == "SHA256SUMS") return a;
    return {};
}

QString checksumOf(const QByteArray& sums, const QString& name) {
    for (const QByteArray& line : sums.split('\n')) {
        QList<QByteArray> parts = line.trimmed().simplified().split(' ');
        if (parts.size() != 2) continue;
        QString file = QString::fromUtf8(parts[1]);
        if (file.startsWith('*')) file = file.mid(1);
        if (file == name) return QString::fromLatin1(parts[0]).toLower();
    }
    return {};
}

static QString shellQuote(const QString& s) { return "'" + QString(s).replace("'", "'\\''") + "'"; }

QString swapScript(bool windows, qint64 pid, const QString& installDir, const QString& stagedDir, const QString& exeName) {
    if (windows) {
        // Windows won't rename a folder that holds a running program, so the move itself waits for the launcher to end
        auto n = [](const QString& p) { return QDir::toNativeSeparators(p); };
        QString inst = n(installDir), staged = n(stagedDir), old = inst + ".old";
        return QString("@echo off\r\n"
                       "set tries=0\r\n"
                       "rmdir /s /q \"%1\" 2>nul\r\n"
                       ":retry\r\n"
                       "move \"%2\" \"%1\" >nul 2>&1 && goto moved\r\n"
                       "set /a tries+=1\r\n"
                       "if %tries% GEQ 90 exit /b 1\r\n"
                       "timeout /t 1 /nobreak >nul\r\n"
                       "goto retry\r\n"
                       ":moved\r\n"
                       "move \"%3\" \"%2\" >nul 2>&1 || (move \"%1\" \"%2\" >nul & exit /b 1)\r\n"
                       "start \"\" \"%2\\%4\"\r\n"
                       "rmdir /s /q \"%1\" 2>nul\r\n")
            .arg(old, inst, staged, exeName);
    }
    return QString("#!/bin/sh\n"
                   "while kill -0 %1 2>/dev/null; do sleep 0.5; done\n"
                   "rm -rf %2.old\n"
                   "mv %2 %2.old || exit 1\n"
                   "mv %3 %2 || { mv %2.old %2; exit 1; }\n"
                   "nohup %2/%4 >/dev/null 2>&1 &\n"
                   "rm -rf %2.old\n")
        .arg(QString::number(pid), shellQuote(installDir), shellQuote(stagedDir), exeName);
}

} // namespace UpdateLogic

Updater::Updater(const QString& currentVersion, QObject* parent) : QObject(parent), current_(currentVersion) {
    enabled_ = QSettings().value("checkForUpdates", true).toBool();
    net_.setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);
    net_.setTransferTimeout(20000);
    // The notes the last update stored when it began: shown now if this is the version it fetched (or a later one)
    QSettings settings;
    QString tag = settings.value("pendingNotes/version").toString();
    if (!tag.isEmpty() && !UpdateLogic::newer(tag, current_)) {
        updatedVersion_ = tag;
        updatedNotes_ = settings.value("pendingNotes/text").toString();
        settings.remove("pendingNotes");
    }
}

void Updater::closeUpdated() {
    updatedVersion_.clear();
    updatedNotes_.clear();
    emit changed();
}

void Updater::setEnabled(bool on) {
    enabled_ = on;
    QSettings().setValue("checkForUpdates", on);
    emit changed();
}

bool Updater::canApply() const {
    if (UpdateLogic::packageEnding().isEmpty() || qEnvironmentVariableIsSet("APPIMAGE")) return false;
    QDir install(QCoreApplication::applicationDirPath());
    if (install.exists("CMakeCache.txt") || QFileInfo::exists(install.filePath("../CMakeCache.txt"))) return false; // a build tree
    QDir parent = install;
    if (!parent.cdUp()) return false;
    return QFileInfo(install.absolutePath()).isWritable() && QFileInfo(parent.absolutePath()).isWritable();
}

QString Updater::workDir() const {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/update";
    QDir().mkpath(dir);
    return dir;
}

void Updater::fail(const QString& why) {
    QSettings().remove("pendingNotes"); // no update came, so no notes to show
    state_ = "failed";
    error_ = why;
    emit changed();
}

void Updater::dismiss() {
    state_ = "idle";
    emit changed();
}

void Updater::openPage() const {
    QString page = release_.page.isEmpty() ? QString(releasePage) : release_.page;
    QDesktopServices::openUrl(QUrl(page));
}

void Updater::check() {
    if (!enabled_ || qEnvironmentVariableIsSet("INKYPAINT_NO_UPDATE_CHECK") || state_ != "idle") return;
    QString api = qEnvironmentVariable("INKYPAINT_UPDATE_URL", releaseApi);
    QNetworkRequest request{QUrl(api)};
    request.setHeader(QNetworkRequest::UserAgentHeader, "inkypaint");
    request.setRawHeader("Accept", "application/json");
    QNetworkReply* reply = net_.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) return; // offline or blocked: no message, the launcher goes on
        UpdateLogic::Release r = UpdateLogic::parseRelease(reply->readAll());
        if (!r.valid() || !UpdateLogic::newer(r.tag, current_)) return;
        release_ = r;
        sums_ = UpdateLogic::checksumAsset(r);
        state_ = "available";
        emit changed();
    });
}

void Updater::install() {
    UpdateLogic::Asset asset = UpdateLogic::packageAsset(release_, UpdateLogic::packageEnding());
    if (state_ != "available" || !canApply() || !asset.name.size()) {
        openPage();
        return;
    }
    state_ = "downloading";
    progress_ = 0;
    error_.clear();
    QSettings settings; // the update restarts the launcher: the new one shows these notes first
    settings.setValue("pendingNotes/version", release_.tag);
    settings.setValue("pendingNotes/text", release_.notes);
    emit changed();
    if (!sums_.url.isEmpty()) {
        QNetworkRequest request{QUrl(sums_.url)};
        request.setHeader(QNetworkRequest::UserAgentHeader, "inkypaint");
        QNetworkReply* reply = net_.get(request);
        connect(reply, &QNetworkReply::finished, this, [this, reply, asset] {
            reply->deleteLater();
            QString expected;
            if (reply->error() == QNetworkReply::NoError) expected = UpdateLogic::checksumOf(reply->readAll(), asset.name);
            download(asset, expected);
        });
    } else {
        download(asset, {});
    }
}

void Updater::download(const UpdateLogic::Asset& asset, const QString& expected) {
    QNetworkRequest request{QUrl(asset.url)};
    request.setHeader(QNetworkRequest::UserAgentHeader, "inkypaint");
    net_.setTransferTimeout(0); // a big file: the timeout of the check would cut it
    QNetworkReply* reply = net_.get(request);
    QString path = workDir() + "/" + asset.name;
    auto* file = new QFile(path, reply);
    if (!file->open(QIODevice::WriteOnly)) {
        reply->abort();
        reply->deleteLater();
        net_.setTransferTimeout(20000);
        fail("Can't write the download to " + path + ".");
        return;
    }
    connect(reply, &QNetworkReply::readyRead, this, [reply, file] { file->write(reply->readAll()); });
    connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 got, qint64 total) {
        progress_ = total > 0 ? double(got) / double(total) : 0;
        emit changed();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, file, path, expected] {
        net_.setTransferTimeout(20000);
        file->write(reply->readAll());
        file->close();
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) return fail("The download failed: " + reply->errorString());
        if (!expected.isEmpty()) {
            QFile in(path);
            QCryptographicHash hash(QCryptographicHash::Sha256);
            if (!in.open(QIODevice::ReadOnly) || !hash.addData(&in) ||
                QString::fromLatin1(hash.result().toHex()) != expected) {
                QFile::remove(path);
                return fail("The download doesn't match its checksum, so it was thrown away.");
            }
        }
        unpack(path);
    });
}

void Updater::unpack(const QString& archive) {
    QDir install(QCoreApplication::applicationDirPath());
    QDir parent = install;
    parent.cdUp();
    QString staging = parent.absoluteFilePath(install.dirName() + ".update");
    QDir(staging).removeRecursively();
    QDir().mkpath(staging);
    auto* tar = new QProcess(this);
    // tar unpacks both the zip (Windows 10 and later have bsdtar) and the tar.gz
    connect(tar, &QProcess::finished, this, [this, tar, staging, install, parent](int code, QProcess::ExitStatus) {
        tar->deleteLater();
        if (code != 0) {
            QDir(staging).removeRecursively();
            return fail("Couldn't unpack the update.");
        }
        QString exe = QFileInfo(QCoreApplication::applicationFilePath()).fileName();
        QString root = staging;
        if (!QFileInfo::exists(staging + "/" + exe)) {
            QStringList dirs = QDir(staging).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
            if (dirs.size() == 1 && QFileInfo::exists(staging + "/" + dirs[0] + "/" + exe)) root = staging + "/" + dirs[0];
            else {
                QDir(staging).removeRecursively();
                return fail("The update doesn't hold the launcher.");
            }
        }
        QString ready = parent.absoluteFilePath(install.dirName() + ".new");
        QDir(ready).removeRecursively();
        if (!QDir().rename(root, ready)) return fail("Couldn't prepare the update.");
        if (root != staging) QDir(staging).removeRecursively();
        swapAndQuit(ready);
    });
    tar->start("tar", {"-xf", archive, "-C", staging});
    if (!tar->waitForStarted(5000)) {
        tar->deleteLater();
        fail("This system has no tar to unpack the update with.");
    }
}

void Updater::swapAndQuit(const QString& stagedDir) {
    const bool windows =
#ifdef Q_OS_WIN
        true;
#else
        false;
#endif
    QString exe = QFileInfo(QCoreApplication::applicationFilePath()).fileName();
    QString script = workDir() + (windows ? "/swap.cmd" : "/swap.sh");
    QFile f(script);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return fail("Couldn't write the update's script.");
    f.write(UpdateLogic::swapScript(windows, QCoreApplication::applicationPid(), QCoreApplication::applicationDirPath(),
                                    stagedDir, exe)
                .toUtf8());
    f.close();
    f.setPermissions(f.permissions() | QFileDevice::ExeOwner);
    bool ok = windows ? QProcess::startDetached("cmd.exe", {"/c", QDir::toNativeSeparators(script)})
                      : QProcess::startDetached("/bin/sh", {script});
    if (!ok) return fail("Couldn't start the update.");
    QCoreApplication::quit();
}
