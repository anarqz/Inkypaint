// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "modsmodel.h"
#include "grid0patches.h"
#include "modfiles.h"
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>

static const QString grid0Prefix = QStringLiteral("grid0plus-"); // managed by the Online page
static const QString section = QStringLiteral("Game");

ModsModel::ModsModel(const GamePaths* paths, GameSettings* settings, QObject* parent)
    : QObject(parent), paths_(paths), settings_(settings) {}

QVariantList ModsModel::mods() const {
    QVariantList localized;
    localized.reserve(mods_.size());
    for (const auto& mod : mods_) {
        QVariantMap fields = mod.fields;
        fields.insert("issue", mod.issue.text());
        localized.append(fields);
    }
    return localized;
}

QString ModsModel::folder() const { return paths_->modsDir(); }

void ModsModel::refresh() {
    const QString off = settings_->value("mods_off"), dir = folder();
    mods_.clear();
    bool anyEnabledUserCode = false;
    for (const QString& name : ModFiles::list(dir)) {
        if (name.startsWith(grid0Prefix) || Library::plugins().contains(name)) continue; // the library's to manage
        const QString mod = QDir(dir).filePath(name);
        UiMessage issue = ModFiles::normalizeInstalled(mod);
        const bool on = !ModFiles::isOff(off, name);
        const bool code = ModFiles::hasCode(mod);
        if (on && code) anyEnabledUserCode = true;
        mods_.append(Mod{{{"name", name},
                                 {"on", on},
                                 {"romfs", ModFiles::hasRomfs(mod)},
                                 {"sdmc", ModFiles::hasSdmc(mod)},
                                 {"code", code}}, std::move(issue)});
    }
    const QString stampPath = paths_->modsStampFile();
    if (!paths_->isPrepared()) {
        needsRecompile_ = false;
    } else if (QFileInfo::exists(stampPath)) {
        // Exact ExeFS mod stamp comparison (user code mods + LinkSol patches)
        needsRecompile_ = ModFiles::stamp(dir, off) != ModFiles::recorded(stampPath);
    } else {
        // Pre-mods.stamp work dir: only prompt if an enabled user code mod exists
        needsRecompile_ = anyEnabledUserCode;
    }
    emit changed();
}

void ModsModel::setOn(const QString& name, bool on) {
    settings_->setRaw("mods_off", ModFiles::setOff(settings_->value("mods_off"), name, !on), section);
    refresh();
}

void ModsModel::remove(const QString& name) {
    if (name.isEmpty() || name.contains('/') || name.contains('\\') || name.startsWith('.')) return;
    if (!QDir(QDir(folder()).filePath(name)).removeRecursively())
        error_ = uiMessage("Couldn't remove all of %1. Is the game running?", name);
    else
        notice_ = uiMessage("Removed %1.", name);
    settings_->setRaw("mods_off", ModFiles::setOff(settings_->value("mods_off"), name, false), section);
    refresh();
}

void ModsModel::reveal() {
    QDir().mkpath(folder());
    revealInFileManager(folder());
}

void ModsModel::dismiss() {
    error_.clear();
    notice_.clear();
    emit changed();
}

/// An archive unpacked into dir: Windows' own tar (bsdtar, which reads .zip, .7z and .rar), or what the system has
static UiMessage unpack(const QString& archive, const QString& dir) {
    struct Tool {
        QString name;
        QStringList args;
    };
    const QString lower = archive.toLower();
    QList<Tool> tools{{"bsdtar", {"-xf", archive, "-C", dir}}};
#ifdef Q_OS_WIN
    tools.prepend({QDir(qEnvironmentVariable("SystemRoot", "C:\\Windows")).filePath("System32/tar.exe"), {"-xf", archive, "-C", dir}});
#endif
    if (lower.endsWith(".zip")) tools << Tool{"unzip", {"-q", archive, "-d", dir}};
    tools << Tool{"7z", {"x", "-y", "-o" + dir, archive}} << Tool{"7za", {"x", "-y", "-o" + dir, archive}};
    bool anyTool = false;
    for (const Tool& t : tools) {
        QString program = QFileInfo(t.name).isAbsolute() ? t.name : QStandardPaths::findExecutable(t.name);
        if (program.isEmpty() || !QFileInfo::exists(program)) continue;
        anyTool = true;
        QProcess p;
        p.start(program, t.args);
        if (p.waitForFinished(10 * 60 * 1000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) return {};
        QDir(dir).removeRecursively();
        QDir().mkpath(dir);
    }
    return anyTool ? uiMessage("Couldn't unpack %1. Unpack it yourself and add the folder.", QFileInfo(archive).fileName())
                   : uiMessage("Nothing here can unpack %1. Unpack it yourself and add the folder.", QFileInfo(archive).fileName());
}

void ModsModel::add(const QString& source) {
    if (busy_) return;
    QUrl u(source);
    const QString path = QDir::cleanPath(u.isLocalFile() ? u.toLocalFile() : source), mods = folder();
    const QFileInfo info(path);
    if (!info.exists()) return;
    busy_ = true;
    error_.clear();
    notice_.clear();
    emit changed();
    // Copying (a RomFS mod can be large) and unpacking run off the UI thread
    QThread* worker = QThread::create([this, path, mods, info] {
        QStringList added;
        UiMessage error;
        QDir().mkpath(mods);
        QTemporaryDir unpacked(QFileInfo(mods).path() + "/.mod-unpacking-XXXXXX"); // beside mods/, never in it
        QString base = path, fallback = info.isDir() ? info.fileName() : info.completeBaseName();
        if (!info.isDir()) {
            if (!unpacked.isValid()) error = uiMessage("Couldn't make room to unpack the mod.");
            else if ((error = unpack(path, unpacked.path())).isEmpty()) base = unpacked.path();
        }
        if (error.isEmpty()) {
            const QStringList roots = ModFiles::roots(base);
            if (roots.isEmpty())
                error = uiMessage("%1 has no romfs or exefs folder, so it isn't a mod inkypaint can use. A mod keeps its files in romfs/ (and code patches in exefs/).", fallback);
            for (const QString& root : roots) {
                QString name = ModFiles::freeName(mods, root == base ? fallback : QFileInfo(root).fileName(), fallback);
                if (!ModFiles::install(root, QDir(mods).filePath(name), &error, base)) break;
                added << name;
            }
        }
        QMetaObject::invokeMethod(this, [this, added, error] { finished(added, error); }, Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void ModsModel::finished(const QStringList& added, const UiMessage& error) {
    busy_ = false;
    error_ = error;
    notice_ = added.isEmpty() ? UiMessage()
              : added.size() == 1 ? uiMessage("Added %1.", added[0])
                                  : uiMessage("Added %1 mods: %2.", QString::number(added.size()), added.join(", "));
    refresh();
}
