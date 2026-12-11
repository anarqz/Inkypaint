// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "game.h"
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUrl>
#include <QCryptographicHash>

#ifdef Q_OS_WIN
static const QString exe = QStringLiteral(".exe");
#else
static const QString exe;
#endif

QString GamePaths::appData() {
    // AppLocalDataLocation is %LOCALAPPDATA%\<org>\<app>: the organisation is left empty, so it is ...\inkypaint
    QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return QDir(base).filePath(QStringLiteral("inkypaint"));
}
QString GamePaths::defaultData() { return QDir(appData()).filePath(QStringLiteral("data")); }
QString GamePaths::logs() { return QDir(appData()).filePath(QStringLiteral("logs")); }
/// An extraction is whole: exefs/main and romfs/ are both there
static bool holdsGame(const QString& folder) {
    return QFileInfo(QDir(folder).filePath(QStringLiteral("exefs/main"))).isFile() &&
           QFileInfo(QDir(folder).filePath(QStringLiteral("romfs"))).isDir();
}
QString GamePaths::work() const {
    if (raiders() && !sourcePackage.isEmpty() && sourceFolder.isEmpty()) {
        QFile file(sourcePackage);
        // Header/TOC digest and file size distinguish archives without hashing gigabytes in the UI.
        QByteArray identity = QFileInfo(sourcePackage).absoluteFilePath().toUtf8();
        if (file.open(QIODevice::ReadOnly)) identity += file.read(128);
        identity += QByteArray::number(QFileInfo(sourcePackage).size());
        return QDir(data).filePath("work/raiders-nup/" + QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex()));
    }
    if (!sourceFolder.isEmpty()) return sourceFolder;
    // a game set up without a work/ folder keeps its extraction in its own data folder: it is recompiled from there
    const QString own = QDir(data).filePath(raiders() ? QStringLiteral("work/raiders") : QStringLiteral("work/splatoon3"));
    const QString kept = QDir(gameDir()).filePath(titleID + QStringLiteral("_data"));
    return !holdsGame(own) && holdsGame(kept) ? kept : own;
}
QString GamePaths::recompiled() const { return QDir(data).filePath(QStringLiteral("recompiled")); }
QString GamePaths::gameDir() const { return QDir(recompiled()).filePath(titleID); }
QString GamePaths::executable() const { return QDir(gameDir()).filePath(titleID + exe); }
// The runtime keeps a game's settings, logs and state beside it, except when the data folder is the user's own
// (<XDG data>/scarletnx): then they go to the XDG config and state folders (snx_app_kind_default in common.c)
QString GamePaths::kindDir(const QString& xdgVariable, const QString& fallback) const {
#if defined(Q_OS_LINUX)
    auto userBase = [](const QString& variable, const QString& home) {
        const QString value = qEnvironmentVariable(variable.toUtf8().constData());
        return QDir::cleanPath(value.startsWith('/') ? value : QDir::home().filePath(home));
    };
    const QString own = QFileInfo(QDir(userBase("XDG_DATA_HOME", ".local/share")).filePath("scarletnx")).canonicalFilePath();
    // the game's folder can be a link into it (the launcher's recompiled/<id> -> the runtime's): the runtime resolves it
    const QString mine = QFileInfo(gameDir()).canonicalFilePath();
    if (!own.isEmpty() && mine == QDir(own).filePath("recompiled/" + titleID))
        return QDir(QDir(userBase(xdgVariable, fallback)).filePath("scarletnx/recompiled")).filePath(titleID);
#else
    Q_UNUSED(xdgVariable) Q_UNUSED(fallback)
#endif
    return gameDir();
}
QString GamePaths::runtimeUserData() {
#if defined(Q_OS_WIN)
    const QString base = QDir::fromNativeSeparators(qEnvironmentVariable("APPDATA"));
#elif defined(Q_OS_MACOS)
    const QString base = QDir::home().filePath(QStringLiteral("Library/Application Support"));
#else
    const QString xdg = qEnvironmentVariable("XDG_DATA_HOME");
    const QString base = xdg.startsWith('/') ? xdg : QDir::home().filePath(QStringLiteral(".local/share"));
#endif
    return QDir::cleanPath(QDir(base).filePath(QStringLiteral("scarletnx")));
}
// As the runtime's snx_menu_dir: only its own user folder or a .scarletnx folder above the game is a shared data root
QString GamePaths::sharedSaveDirectory() const {
    QString user = QFileInfo(runtimeUserData()).canonicalFilePath();
    if (user.isEmpty()) user = runtimeUserData();
    QString resolved = QFileInfo(gameDir()).canonicalFilePath();
    QDir folder(resolved.isEmpty() ? QDir::cleanPath(gameDir()) : resolved);
    do {
        if (folder.absolutePath() == user || folder.dirName() == QStringLiteral(".scarletnx"))
            return folder.filePath(QStringLiteral("save"));
    } while (folder.cdUp() && !folder.isRoot());
    return QDir(user).filePath(QStringLiteral("save"));
}
QStringList GamePaths::saveDirectories(const QString& layout) const {
    const QString global = sharedSaveDirectory();
    const QString game = QDir(gameDir()).filePath(titleID + QStringLiteral("_data/save"));
    auto holds = [](const QString& folder) {
        return !QDir(folder).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty();
    };
    bool hasGlobal = false;
    for (const QString& kind : QDir(global).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (kind.startsWith(QStringLiteral("user.")) || kind == QStringLiteral("device") || kind == QStringLiteral("bcat") ||
            kind == QStringLiteral("cache"))
            hasGlobal = hasGlobal || holds(QDir(global).filePath(kind + '/' + titleID));
    bool hasGame = false; // a save, not the empty folders a mount made
    for (const QString& kind : QDir(game).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        hasGame = hasGame || holds(QDir(game).filePath(kind));
    const bool own = layout == QStringLiteral("game");
    QStringList found;
    if (own ? hasGame : hasGlobal) found << (own ? game : global);
    if (own ? hasGlobal : hasGame) found << (own ? global : game);
    return found.isEmpty() ? QStringList{own ? game : global} : found;
}
QString GamePaths::settings() const {
    return QDir(kindDir("XDG_CONFIG_HOME", ".config")).filePath(titleID + QStringLiteral(".ini"));
}
QString GamePaths::gameLog() const {
    return QDir(kindDir("XDG_STATE_HOME", ".local/state")).filePath(titleID + QStringLiteral(".log"));
}
bool GamePaths::isExtracted() const { return holdsGame(work()); }
QString GamePaths::code() const {
#ifdef Q_OS_WIN
    return QDir(gameDir()).filePath(titleID + QStringLiteral("_code.dll"));
#else
    return QDir(gameDir()).filePath(titleID + QStringLiteral("_code.so"));
#endif
}
bool GamePaths::isPrepared() const {
    QFileInfo f(executable());
    return f.isFile() && f.isExecutable() && QFileInfo(code()).isFile();
}

QString Bundled::runtimeIn(const QString& applicationDirectory) {
    const QString env = qEnvironmentVariable("INKYPAINT_RUNTIME");
    if (!env.isEmpty()) return QFileInfo(env).absoluteFilePath();
    const QDir application(applicationDirectory);
    const QString packaged = application.filePath(QStringLiteral("runtime/scarletnx") + exe);
    if (QFileInfo::exists(packaged)) return packaged;
    const QString beside = application.filePath(QStringLiteral("scarletnx") + exe);
    if (QFileInfo::exists(beside)) return beside;
    // Source builds have two CMake output directories. Recognize a checkout,
    // then inspect its known runtime outputs rather than searching arbitrary files.
    QDir parent(applicationDirectory);
    for (int depth = 0; depth < 7; ++depth) {
        if (QFileInfo::exists(parent.filePath(QStringLiteral("src/nx/CMakeLists.txt"))) &&
            QFileInfo::exists(parent.filePath(QStringLiteral("src/launcher-qt/CMakeLists.txt")))) {
#ifdef Q_OS_WIN
            const QStringList builds = {QStringLiteral("build/windows"), QStringLiteral("build/default"), QStringLiteral("build")};
#elif defined(Q_OS_MACOS)
            const QStringList builds = {QStringLiteral("build/macos"), QStringLiteral("build/default"), QStringLiteral("build")};
#else
            const QStringList builds = {QStringLiteral("build/linux"), QStringLiteral("build/default"), QStringLiteral("build")};
#endif
            for (const QString& build : builds) {
                const QString candidate = parent.filePath(build + QStringLiteral("/scarletnx") + exe);
                if (QFileInfo::exists(candidate)) return candidate;
            }
            break;
        }
        if (!parent.cdUp()) break;
    }
    return packaged;
}
QString Bundled::runtime() { return runtimeIn(QCoreApplication::applicationDirPath()); }
bool Bundled::isComplete() {
    const QFileInfo file(runtime());
    return file.isFile() && file.isExecutable();
}
QProcessEnvironment Bundled::environment(bool linksolStdin) {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("INKYPAINT_LAUNCHER"), QStringLiteral("1")); // Escape asks the launcher first
    if (linksolStdin) env.insert(QStringLiteral("INKYPAINT_LINKSOL_STDIN"), QStringLiteral("1"));
    else env.remove(QStringLiteral("INKYPAINT_LINKSOL_STDIN"));
    return env;
}

qint64 freeSpace(const QString& path) {
    QString p = path;
    while (!p.isEmpty() && !QFileInfo::exists(p)) {
        QString up = QFileInfo(p).absolutePath();
        if (up == p) break;
        p = up;
    }
    QStorageInfo s(p);
    return s.isValid() ? s.bytesAvailable() : -1;
}

QString displayPath(const QString& path) {
    QString p = QDir::toNativeSeparators(QDir::cleanPath(path));
#ifndef Q_OS_WIN
    QString home = QDir::homePath();
    if (p == home || p.startsWith(home + QLatin1Char('/'))) p = QLatin1Char('~') + p.mid(home.size());
#endif
    return p;
}

void revealInFileManager(const QString& path) {
#ifdef Q_OS_WIN
    if (QFileInfo::exists(path)) {
        QProcess::startDetached(QStringLiteral("explorer.exe"),
                                {QStringLiteral("/select,") + QDir::toNativeSeparators(path)});
        return;
    }
#endif
    QFileInfo f(path);
    QDesktopServices::openUrl(QUrl::fromLocalFile(f.isDir() ? path : f.absolutePath()));
}
