// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "modsmodel.h"
#include "modfiles.h"
#include "../common/utilities/coxx_patch.h"
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <algorithm>

static const QString linksolPrefix = "linksolplus-"; // the Online page's
static const QString section = "Game";

static const QString coxxFolder = "inkypaint-coxxs";
static const QString coxxCatalog = "catalog.txt";


static QByteArray readCatalog(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 256 * 1024) return {};
    return file.readAll();
}

static QVariantList coxxSections(const QList<QByteArray>& lines) {
    QVariantList result;
    QByteArray comment;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const auto line = lines[i].trimmed();
        if (line == "@stop") break;
        if (line.startsWith("//")) comment = line.mid(2).trimmed();
        else if (line == "@enabled" || line == "@disabled") {
            result.append(QVariantMap{{"name", QString::fromUtf8(comment)}, {"line", i}, {"on", line == "@enabled"}});
            comment.clear();
        }
    }
    return result;
}

static bool saveCatalog(const QString& path, const QList<QByteArray>& lines) {
    QSaveFile file(path);
    const auto data = lines.join('\n');
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

ModsModel::ModsModel(const GamePaths* paths, GameSettings* settings, QObject* parent)
    : QObject(parent), paths_(paths), settings_(settings) {}

QString ModsModel::folder() const { return QDir(paths_->gameDir()).filePath(paths_->titleID + "_data/mods"); }

void ModsModel::refresh() {
    const QString off = settings_->value("mods_off"), dir = folder();
    mods_.clear();
    coxxPatches_.clear();
    coxxNeedsPreparation_ = false;
    if (!paths_->raiders()) {
        const QDir catalog(QDir(dir).filePath(coxxFolder));
        const QString active = QDir(dir).filePath("../" SNX_COXX_SELECTION);
        const QString legacy = catalog.filePath("exefs/coxxs.pchtxt");
        if (QFileInfo::exists(legacy) && !QFileInfo::exists(active) && !QFile::rename(legacy, active))
            error_ = tr("Couldn’t move the existing Coxxs patch selection.");
        const auto stamp = readCatalog(QDir(paths_->gameDir()).filePath(paths_->titleID + ".abi"));
        coxxNeedsPreparation_ = paths_->isPrepared() && QFileInfo::exists(catalog.filePath(coxxCatalog))
                                 && !stamp.contains(SNX_COXX_READY);
        coxxPatches_ = coxxSections(readCatalog(QFileInfo::exists(active) ? active : catalog.filePath(coxxCatalog)).split('\n'));
    }
    for (const QString& name : ModFiles::list(dir)) {
        if (name.startsWith(linksolPrefix) || name == coxxFolder) continue;
        QString mod = QDir(dir).filePath(name);
        const QString issue = ModFiles::normalizeInstalled(mod);
        mods_.append(QVariantMap{{"name", name},
                                 {"issue", issue},
                                 {"on", !ModFiles::isOff(off, name)},
                                 {"romfs", ModFiles::hasRomfs(mod)},
                                 {"sdmc", ModFiles::hasSdmc(mod)},
                                 {"code", ModFiles::hasCode(mod)}});
    }
    // the code the game was recompiled with, against the code mods played now (LinkSol's included)
    needsRecompile_ = paths_->isPrepared() &&
                      ModFiles::stamp(dir, off) != ModFiles::recorded(QDir(paths_->gameDir()).filePath(paths_->titleID + ".abi"));
    emit changed();
}

void ModsModel::importCoxxPatches(const QUrl& url) {
    if (paths_->raiders() || !url.isLocalFile()) return;
    const QDir catalog(QDir(folder()).filePath(coxxFolder));
    if (QFileInfo::exists(QDir(folder()).filePath("../" SNX_COXX_SELECTION))) {
        error_ = tr("Turn off the selected patches before replacing the catalog.");
        emit changed();
        return;
    }
    auto lines = readCatalog(url.toLocalFile()).split('\n');
    const auto sections = coxxSections(lines);
    if (lines.first().trimmed() != "@nsobid-90550D9101B015325E1A1C2D4195ADB462422D52" || sections.isEmpty()) {
        error_ = tr("Choose Coxxs' Splatoon 3 12.0.1 patch file.");
        emit changed();
        return;
    }
    for (const auto& section : sections) lines[section.toMap().value("line").toLongLong()] = "@disabled";
    error_.clear();
    if (!QDir().mkpath(catalog.path()) || !saveCatalog(catalog.filePath(coxxCatalog), lines))
        error_ = tr("Couldn't save the patch catalog.");
    refresh();
}

void ModsModel::setCoxxPatch(int index, bool enabled) {
    if (paths_->raiders()) return;
    const QDir catalog(QDir(folder()).filePath(coxxFolder));
    const QString active = QDir(folder()).filePath("../" SNX_COXX_SELECTION);
    const bool exists = QFileInfo::exists(active);
    auto lines = readCatalog(exists ? active : catalog.filePath(coxxCatalog)).split('\n');
    const auto sections = coxxSections(lines);
    if (index < 0 || index >= sections.size()) return;
    lines[sections[index].toMap().value("line").toLongLong()] = enabled ? "@enabled" : "@disabled";
    const auto updated = coxxSections(lines);
    const bool any = std::any_of(updated.begin(), updated.end(), [](const QVariant& entry) {
        return entry.toMap().value("on").toBool();
    });
    error_.clear();
    if (any ? !saveCatalog(active, lines) : exists && !QFile::remove(active))
        error_ = tr("Couldn't save the patch selection.");
    refresh();
}

void ModsModel::setOn(const QString& name, bool on) {
    settings_->setRaw("mods_off", ModFiles::setOff(settings_->value("mods_off"), name, !on), section);
    refresh();
}

void ModsModel::remove(const QString& name) {
    if (name.isEmpty() || name.contains('/') || name.contains('\\') || name.startsWith('.')) return;
    if (!QDir(QDir(folder()).filePath(name)).removeRecursively()) error_ = tr("Couldn't remove all of %1. Is the game running?").arg(name);
    else notice_ = tr("Removed %1.").arg(name);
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
static QString unpack(const QString& archive, const QString& dir) {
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
    return anyTool ? ModsModel::tr("Couldn't unpack %1. Unpack it yourself and add the folder.").arg(QFileInfo(archive).fileName())
                   : ModsModel::tr("Nothing here can unpack %1. Unpack it yourself and add the folder.").arg(QFileInfo(archive).fileName());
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
    // the copying (a RomFS mod can be large) and unpacking happen away from the window's thread
    QThread* worker = QThread::create([this, path, mods, info] {
        QStringList added;
        QString error;
        QDir().mkpath(mods);
        QTemporaryDir unpacked(QFileInfo(mods).path() + "/.mod-unpacking-XXXXXX"); // beside mods/, never in it
        QString base = path, fallback = info.isDir() ? info.fileName() : info.completeBaseName();
        if (!info.isDir()) {
            if (!unpacked.isValid()) error = tr("Couldn't make room to unpack the mod.");
            else if ((error = unpack(path, unpacked.path())).isEmpty()) base = unpacked.path();
        }
        if (error.isEmpty()) {
            const QStringList roots = ModFiles::roots(base);
            if (roots.isEmpty())
                error = tr("%1 has no romfs or exefs folder, so it isn't a mod inkypaint can use. A mod keeps its files in romfs/ (and code patches in exefs/).").arg(fallback);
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

void ModsModel::finished(const QStringList& added, const QString& error) {
    busy_ = false;
    error_ = error;
    notice_ = added.isEmpty() ? QString()
              : added.size() == 1 ? tr("Added %1.").arg(added[0])
                                  : tr("Added %1 mods: %2.").arg(added.size()).arg(added.join(", "));

    refresh();
}
