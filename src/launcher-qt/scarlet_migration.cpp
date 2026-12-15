// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "scarlet_migration.h"
#include "game.h"
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

namespace {

bool isExecutableOrBinaryFile(const QFileInfo& fi) {
    const QString name = fi.fileName().toLower();
    const QString suf = fi.suffix().toLower();
    if (suf == "exe" || suf == "dll" || suf == "so" || suf == "dylib" ||
        suf == "appimage" || suf == "msi" || suf == "bat" || suf == "cmd" ||
        suf == "sh" || suf == "pdb" || suf == "elf" || suf == "nro" || suf == "nso") {
        return true;
    }
    if (name == "inkypaint" || name == "splatoon3" || name.startsWith("scarletnx") ||
        name == "inkypaint-aot-run" || name.contains(".so.")) {
        return true;
    }
#ifndef Q_OS_WIN
    // Skip extensionless ELF/Mach-O executables (e.g. old ScarletNX Linux binary).
    if (suf.isEmpty() && fi.isExecutable()) return true;
#endif
    return false;
}

bool hasNonEmptyDir(const QString& path) {
    if (path.isEmpty()) return false;
    QDir d(path);
    if (!d.exists()) return false;
    return !d.entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot).isEmpty();
}

bool copyDirectorySafe(const QString& srcPath, const QString& dstPath,
                       bool skipGrid0PlusDirs, QString* errorOut) {
    const QDir srcDir(srcPath);
    if (!srcDir.exists()) return true;
    QDir().mkpath(dstPath);

    QDirIterator it(srcPath, QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        if (fi.isSymLink()) continue;

        const QString rel = srcDir.relativeFilePath(fi.filePath());
        const QString firstSeg = rel.section(QLatin1Char('/'), 0, 0).section(QLatin1Char('\\'), 0, 0);
        if (skipGrid0PlusDirs && firstSeg.startsWith(QStringLiteral("grid0plus-"), Qt::CaseInsensitive)) {
            continue;
        }
        // Never carry over old ScarletNX recompiled runtime dirs or executable binaries.
        if (firstSeg.compare(QStringLiteral("recompiled"), Qt::CaseInsensitive) == 0) continue;

        const QString outPath = QDir(dstPath).filePath(rel);
        if (fi.isDir()) {
            QDir().mkpath(outPath);
            continue;
        }
        if (isExecutableOrBinaryFile(fi)) continue;

        QDir().mkpath(QFileInfo(outPath).absolutePath());
        if (QFileInfo::exists(outPath)) continue; // preserve existing target files
        if (!QFile::copy(fi.filePath(), outPath)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to copy %1").arg(rel);
            return false;
        }
    }
    return true;
}

QString pickDistinctTargetDir(const QString& sourceRoot, const QString& preferredTarget) {
    const QString srcCanon = QDir::cleanPath(QFileInfo(sourceRoot).absoluteFilePath());
    QString target = preferredTarget.isEmpty() ? GamePaths::defaultData() : QDir::cleanPath(preferredTarget);
    const QString tgtCanon = QDir::cleanPath(QFileInfo(target).absoluteFilePath());

    auto overlaps = [](const QString& a, const QString& b) {
        if (a.compare(b, Qt::CaseInsensitive) == 0) return true;
        const QString aSlash = a.endsWith('/') ? a : (a + '/');
        const QString bSlash = b.endsWith('/') ? b : (b + '/');
        return a.startsWith(bSlash, Qt::CaseInsensitive) || b.startsWith(aSlash, Qt::CaseInsensitive);
    };

    if (overlaps(srcCanon, tgtCanon)) {
        target = QDir(GamePaths::appData()).filePath(QStringLiteral("nxnative-migrated"));
    }
    return QDir::cleanPath(target);
}

bool isNxnativeDir(const QString& root) {
    const QDir d(root);
    return QFileInfo(d.filePath(QStringLiteral("pc/build/aot/inkypaint-aot-run"))).isFile() ||
           QFileInfo(d.filePath(QStringLiteral("pc/build/aot/inkypaint-aot-run.exe"))).isFile() ||
           QFileInfo(d.filePath(QStringLiteral("work/") + Game::titleID + QStringLiteral("/pc/build/aot/inkypaint-aot-run"))).isFile() ||
           QFileInfo(d.filePath(QStringLiteral("work/") + Game::titleID + QStringLiteral("/pc/build/aot/inkypaint-aot-run.exe"))).isFile();
}

ScarletMigrationCandidate inspectRoot(const QString& root, const QString& preferredTarget) {
    ScarletMigrationCandidate cand;
    const QDir d(root);
    if (!d.exists()) return cand;

    const QString recompiledTitle = d.filePath(QStringLiteral("recompiled/") + Game::titleID);
    const QString scarletSaveDir = d.filePath(QStringLiteral("save"));
    const QString scarletTitleSave = QDir(scarletSaveDir).filePath(Game::titleID);
    const bool looksLikeScarletRuntime =
        d.dirName().compare(QStringLiteral("scarletnx"), Qt::CaseInsensitive) == 0 &&
        (hasNonEmptyDir(scarletSaveDir) || hasNonEmptyDir(d.filePath(QStringLiteral("bcat"))));
    const bool looksLikeScarletLauncher = QFileInfo(recompiledTitle).isDir();

    if (!looksLikeScarletRuntime && !looksLikeScarletLauncher) return cand;
    // If this folder already holds a full nxnative build and no ScarletNX recompiled folder, skip.
    if (isNxnativeDir(root) && !looksLikeScarletLauncher && !looksLikeScarletRuntime) return cand;

    cand.sourceRoot = QDir::cleanPath(root);

    // 1. Saves
    for (const QString& s : {
             QDir(recompiledTitle).filePath(QStringLiteral("save")),
             scarletTitleSave,
             scarletSaveDir,
             d.filePath(QStringLiteral("save/") + Game::titleID),
         }) {
        if (hasNonEmptyDir(s)) {
            cand.saveSource = QDir::cleanPath(s);
            break;
        }
    }

    // 2. Settings INI
    for (const QString& ini : {
             QDir(recompiledTitle).filePath(Game::titleID + QStringLiteral(".ini")),
             d.filePath(Game::titleID + QStringLiteral(".ini")),
         }) {
        if (QFileInfo(ini).isFile()) {
            cand.settingsSource = QDir::cleanPath(ini);
            break;
        }
    }

    // 3. Mods
    for (const QString& m : {
             QDir(recompiledTitle).filePath(QStringLiteral("mods")),
             QDir(recompiledTitle).filePath(QStringLiteral("grid0-mods")),
             d.filePath(QStringLiteral("mods")),
         }) {
        if (hasNonEmptyDir(m)) {
            cand.modsSource = QDir::cleanPath(m);
            break;
        }
    }

    // 4. BCAT
    for (const QString& b : {
             QDir(recompiledTitle).filePath(QStringLiteral("bcat")),
             QDir(recompiledTitle).filePath(QStringLiteral("grid0-bcat")),
             d.filePath(QStringLiteral("bcat")),
         }) {
        if (hasNonEmptyDir(b)) {
            cand.bcatSource = QDir::cleanPath(b);
            break;
        }
    }

    // 5. Friends & Images & Icon packs
    for (const QString& fr : {
             QDir(recompiledTitle).filePath(QStringLiteral("grid0-friends.bin")),
             QDir(recompiledTitle).filePath(QStringLiteral("friends.bin")),
             d.filePath(QStringLiteral("friends.bin")),
         }) {
        if (QFileInfo(fr).isFile()) {
            cand.friendsSource = QDir::cleanPath(fr);
            break;
        }
    }
    for (const QString& im : {
             QDir(recompiledTitle).filePath(QStringLiteral("grid0-images")),
             QDir(recompiledTitle).filePath(QStringLiteral("images")),
         }) {
        if (hasNonEmptyDir(im)) {
            cand.imagesSource = QDir::cleanPath(im);
            break;
        }
    }
    for (const QString& ip : {
             QDir(recompiledTitle).filePath(QStringLiteral("icon-packs")),
             d.filePath(QStringLiteral("icon-packs")),
         }) {
        if (hasNonEmptyDir(ip)) {
            cand.iconPacksSource = QDir::cleanPath(ip);
            break;
        }
    }

    cand.targetDataDir = pickDistinctTargetDir(cand.sourceRoot, preferredTarget);
    return cand;
}

} // namespace

QString ScarletMigrationCandidate::summary() const {
    QStringList items;
    if (!saveSource.isEmpty()) items << QStringLiteral("Saves");
    if (!settingsSource.isEmpty()) items << QStringLiteral("Settings");
    if (!modsSource.isEmpty()) items << QStringLiteral("Mods");
    if (!bcatSource.isEmpty()) items << QStringLiteral("BCAT cache");
    if (!friendsSource.isEmpty()) items << QStringLiteral("Friends list");
    if (!imagesSource.isEmpty()) items << QStringLiteral("Album images");
    if (!iconPacksSource.isEmpty()) items << QStringLiteral("Custom icon packs");
    return items.join(QStringLiteral(", "));
}

ScarletMigrationCandidate ScarletMigration::detect(const QStringList& extraSearchRoots,
                                                   const QString& preferredTargetDataDir) {
    QStringList roots = extraSearchRoots;
    if (roots.isEmpty()) {
        const QString genericData = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        const QString home = QDir::homePath();
        if (!genericData.isEmpty()) {
            roots << QDir(genericData).filePath(QStringLiteral("inkypaint/data"))
                  << QDir(genericData).filePath(QStringLiteral("scarletnx"));
        }
#ifdef Q_OS_WIN
        const QString appData = qEnvironmentVariable("APPDATA");
        const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
        if (!localAppData.isEmpty()) {
            roots << QDir(localAppData).filePath(QStringLiteral("inkypaint/data"))
                  << QDir(localAppData).filePath(QStringLiteral("scarletnx"));
        }
        if (!appData.isEmpty()) {
            roots << QDir(appData).filePath(QStringLiteral("inkypaint/data"))
                  << QDir(appData).filePath(QStringLiteral("scarletnx"));
        }
#endif
        if (!home.isEmpty()) {
            roots << QDir(home).filePath(QStringLiteral("Inkypaint/local/data"))
                  << QDir(home).filePath(QStringLiteral("projects/inkypaint/local/data"));
        }
    }

    // Merge launcher data + separate scarletnx runtime save folder if both exist!
    ScarletMigrationCandidate best;
    QStringList seen;
    for (const QString& raw : roots) {
        if (raw.isEmpty()) continue;
        const QString clean = QDir::cleanPath(raw);
        if (seen.contains(clean, Qt::CaseInsensitive)) continue;
        seen << clean;

        ScarletMigrationCandidate cur = inspectRoot(clean, preferredTargetDataDir);
        if (!cur.valid()) continue;

        if (!best.valid()) {
            best = cur;
        } else {
            // Fill any missing slots from a companion ScarletNX directory (e.g. ~/.local/share/scarletnx saves
            // paired with ~/.local/share/inkypaint/data launcher settings/mods).
            if (best.saveSource.isEmpty() && !cur.saveSource.isEmpty()) best.saveSource = cur.saveSource;
            if (best.settingsSource.isEmpty() && !cur.settingsSource.isEmpty()) best.settingsSource = cur.settingsSource;
            if (best.modsSource.isEmpty() && !cur.modsSource.isEmpty()) best.modsSource = cur.modsSource;
            if (best.bcatSource.isEmpty() && !cur.bcatSource.isEmpty()) best.bcatSource = cur.bcatSource;
            if (best.friendsSource.isEmpty() && !cur.friendsSource.isEmpty()) best.friendsSource = cur.friendsSource;
            if (best.imagesSource.isEmpty() && !cur.imagesSource.isEmpty()) best.imagesSource = cur.imagesSource;
            if (best.iconPacksSource.isEmpty() && !cur.iconPacksSource.isEmpty()) best.iconPacksSource = cur.iconPacksSource;
        }
    }
    return best;
}

bool ScarletMigration::migrate(const ScarletMigrationCandidate& cand, QString* errorOut) {
    if (!cand.valid()) {
        if (errorOut) *errorOut = QStringLiteral("No valid ScarletNX Inkypaint data found to migrate.");
        return false;
    }

    GamePaths target;
    target.data = pickDistinctTargetDir(cand.sourceRoot, cand.targetDataDir);
    const QString work = target.workDir();
    if (!QDir().mkpath(work)) {
        if (errorOut) *errorOut = QStringLiteral("Could not create destination folder: %1").arg(work);
        return false;
    }

    if (!cand.saveSource.isEmpty()) {
        const QString saveDst = QDir(target.saveDir()).filePath(QStringLiteral("save"));
        if (!copyDirectorySafe(cand.saveSource, saveDst, false, errorOut)) return false;
    }

    if (!cand.settingsSource.isEmpty() && !QFileInfo::exists(target.settings())) {
        QFile in(cand.settingsSource);
        QFile out(target.settings());
        if (in.open(QIODevice::ReadOnly | QIODevice::Text) &&
            out.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            while (!in.atEnd()) {
                const QByteArray line = in.readLine();
                const QByteArray trimmed = line.trimmed().toLower();
                // Drop any legacy ScarletNX binary/recompiler path keys if present.
                if (trimmed.startsWith("scarletnx") || trimmed.startsWith("recompiled_dir") ||
                    trimmed.startsWith("executable")) {
                    continue;
                }
                out.write(line);
            }
        }
    }

    if (!cand.modsSource.isEmpty()) {
        // Copy user mods while skipping old ScarletNX grid0plus-* patches (LinkSol fetches fresh nxnative patches).
        if (!copyDirectorySafe(cand.modsSource, target.modsDir(), true, errorOut)) return false;
    }

    if (!cand.bcatSource.isEmpty()) {
        if (!copyDirectorySafe(cand.bcatSource, target.bcatDir(), false, errorOut)) return false;
    }

    if (!cand.friendsSource.isEmpty() && !QFileInfo::exists(target.friendsFile())) {
        QFile::copy(cand.friendsSource, target.friendsFile());
    }

    if (!cand.imagesSource.isEmpty()) {
        if (!copyDirectorySafe(cand.imagesSource, target.imagesDir(), false, errorOut)) return false;
    }

    if (!cand.iconPacksSource.isEmpty()) {
        const QString ipDst = QDir(work).filePath(QStringLiteral("icon-packs"));
        if (!copyDirectorySafe(cand.iconPacksSource, ipDst, false, errorOut)) return false;
    }

    return true;
}
