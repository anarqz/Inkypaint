// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "game.h"
#include "grid0.h"
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUrl>

#ifdef Q_OS_WIN
static const QString kExe = QStringLiteral(".exe");
#else
static const QString kExe;
#endif

static bool isNxnativeWorkDir(const QString& dir) {
    if (dir.isEmpty()) return false;
    const QDir d(dir);
    return QFileInfo(d.filePath(QStringLiteral("pc/build/aot/inkypaint-aot-run") + kExe)).isFile() ||
           QFileInfo(d.filePath(QStringLiteral("extract/ExeFS/main"))).isFile() ||
           QFileInfo(d.filePath(QStringLiteral("extract/RomFS.img"))).isFile();
}

namespace {
QString libraryFolder;
QStringList libraryPlugins;
}
void Library::use(const QString& folder, const QStringList& plugins) {
    libraryFolder = QDir::cleanPath(QDir(QDir::fromNativeSeparators(folder)).absolutePath());
    libraryPlugins.clear();
    for (const QString& name : plugins)
        if (!name.isEmpty() && QFileInfo(QDir(libraryFolder).filePath("mods/" + name + "/plugin")).isDir()) libraryPlugins << name;
}
bool Library::active() { return !libraryFolder.isEmpty(); }
QString Library::folder() { return libraryFolder; }
QStringList Library::plugins() { return libraryPlugins; }

QString GamePaths::appData() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return QDir(base).filePath(QStringLiteral("inkypaint"));
}
QString GamePaths::defaultData() { return QDir(appData()).filePath(QStringLiteral("nxnative")); }
QString GamePaths::logs() { return Library::active() ? QDir(Library::folder()).filePath(QStringLiteral("logs")) : QDir(appData()).filePath(QStringLiteral("logs")); }

QString GamePaths::discoverExistingPrepared() {
    QStringList candidates;
    const QString env = qEnvironmentVariable("INKYPAINT_DATA_DIR");
    if (!env.isEmpty()) candidates << env;

    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidates << QDir(appDir).filePath(QStringLiteral("game"))
                   << QDir(appDir).filePath(Game::titleID + QStringLiteral("-work"));
        QDir up(appDir);
        for (int i = 0; i < 6; ++i) {
            candidates << up.filePath(QStringLiteral("the game files/") + Game::titleID + QStringLiteral("-work"));
            if (!up.cdUp()) break;
        }
    }
    candidates << QDir::home().filePath(QStringLiteral("Inkypaint/the game files/") + Game::titleID + QStringLiteral("-work"));

    for (const QString& cand : candidates) {
        GamePaths probe;
        probe.data = QDir::cleanPath(cand);
        if (probe.isPrepared()) return probe.workDir();
    }
    return {};
}

QString GamePaths::workDir() const {
    if (library()) return QDir(data).filePath(QStringLiteral("work"));
    if (isNxnativeWorkDir(data)) return QDir::cleanPath(data);
    const QString named = QDir(data).filePath(titleID + QStringLiteral("-work"));
    if (isNxnativeWorkDir(named)) return QDir::cleanPath(named);
    return QDir::cleanPath(QDir(data).filePath(QStringLiteral("work/") + titleID));
}

QString GamePaths::extractDir() const { return QDir(workDir()).filePath(QStringLiteral("extract")); }
QString GamePaths::exefsDir() const { return QDir(extractDir()).filePath(QStringLiteral("ExeFS")); }
QString GamePaths::romfs() const { return QDir(extractDir()).filePath(QStringLiteral("RomFS.img")); }
QString GamePaths::aocDir() const { return QDir(workDir()).filePath(QStringLiteral("aoc")); }
QString GamePaths::pcDir() const { return QDir(workDir()).filePath(QStringLiteral("pc")); }
QString GamePaths::linkedDir() const { return QDir(pcDir()).filePath(QStringLiteral("linked")); }
QString GamePaths::executable() const { return QDir(pcDir()).filePath(QStringLiteral("build/aot/inkypaint-aot-run") + kExe); }

QString GamePaths::shaderDir() const {
    const QString light = QDir(workDir()).filePath(QStringLiteral("pc-spv-light"));
    if (QFileInfo(light).isDir()) return light;
    const QString full = QDir(workDir()).filePath(QStringLiteral("pc-spv"));
    if (QFileInfo(full).isDir()) return full;
    return light;
}

QString GamePaths::pipelineCache() const { return QDir(pcDir()).filePath(QStringLiteral("vk-pipeline-win.cache")); }

QString GamePaths::profileFile() const {
    const QString local = QDir(workDir()).filePath(QStringLiteral("profile/") + titleID + QStringLiteral("/game.tsv"));
    if (QFileInfo(local).isFile()) return local;
    const QString bundled = Bundled::defaultProfile();
    return QFileInfo(bundled).isFile() ? bundled : local;
}

QString GamePaths::saveDir() const { return library() ? QDir(data).filePath(QStringLiteral("save")) : QDir(workDir()).filePath(QStringLiteral("pc-save")); }
QString GamePaths::modsDir() const { return library() ? QDir(data).filePath(QStringLiteral("mods")) : QDir(workDir()).filePath(QStringLiteral("grid0-mods")); }
QString GamePaths::modsStampFile() const { return QDir(linkedDir()).filePath(QStringLiteral("mods.stamp")); }
QString GamePaths::bcatDir() const { return QDir(workDir()).filePath(QStringLiteral("grid0-bcat")); }
QString GamePaths::friendsFile() const { return QDir(workDir()).filePath(QStringLiteral("grid0-friends.bin")); }
QString GamePaths::imagesDir() const { return QDir(workDir()).filePath(QStringLiteral("grid0-images")); }
QString GamePaths::settings() const { return library() ? QDir(data).filePath(QStringLiteral("inkypaint.ini")) : QDir(workDir()).filePath(titleID + QStringLiteral(".ini")); }
QString GamePaths::gameLog() const { return QDir(workDir()).filePath(titleID + QStringLiteral(".log")); }
QStringList GamePaths::saveDirectories(const QString&) const { return {saveDir()}; }

QString GamePaths::detectedBuildId() const {
    QFile mainNso(QDir(exefsDir()).filePath(QStringLiteral("main")));
    if (mainNso.open(QIODevice::ReadOnly)) {
        const QByteArray hdr = mainNso.read(0x60);
        if (hdr.size() >= 0x60 && hdr.startsWith("NSO0")) {
            return QString::fromLatin1(hdr.mid(0x40, 20).toHex()).toUpper();
        }
    }
    QFile mods(QDir(linkedDir()).filePath(QStringLiteral("modules.tsv")));
    if (mods.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!mods.atEnd()) {
            const QList<QByteArray> cols = mods.readLine().trimmed().split('\t');
            if (cols.size() >= 4 && cols[0] == "main" && cols[3].size() >= 40) {
                return QString::fromLatin1(cols[3].left(40)).toUpper();
            }
        }
    }
    return {};
}

QString GamePaths::version() const {
    const QString bid = detectedBuildId();
    if (bid == QStringLiteral("90550D9101B015325E1A1C2D4195ADB462422D52")) return QStringLiteral("12.0.1");
    if (bid == QStringLiteral("28C4287AEE36F7499DA60F3E68B54C70DA382D75")) return QStringLiteral("11.3.0");
    if (bid.isEmpty()) return Game::version;
    // Another build: name the version the game itself reports, not the one inkypaint targets.
    const QString shown = displayVersion();
    return shown.isEmpty() ? bid.left(8) : shown;
}

QString GamePaths::displayVersion() const {
    // nn::ns::ApplicationControlProperty::DisplayVersion: char[0x10] at 0x3060, NUL-padded.
    QFile nacp(QDir(extractDir()).filePath(QStringLiteral("control.nacp")));
    if (!nacp.open(QIODevice::ReadOnly) || !nacp.seek(0x3060)) return {};
    QByteArray v = nacp.read(0x10);
    if (const qsizetype nul = v.indexOf('\0'); nul >= 0) v.truncate(nul);
    for (const char c : v)
        if (c < 0x20 || c > 0x7e) return {};
    return QString::fromLatin1(v);
}

bool GamePaths::onlineSupported() const {
    const QString bid = detectedBuildId();
    return bid.isEmpty() || Grid0::supportedBuilds.contains(bid);
}

bool GamePaths::isExtracted() const {
    const QDir w(workDir());
    return QFileInfo(w.filePath(QStringLiteral("extract/ExeFS/main"))).isFile() &&
           QFileInfo(w.filePath(QStringLiteral("extract/RomFS.img"))).isFile();
}

bool GamePaths::isPrepared() const {
    const QDir w(workDir());
    const QFileInfo exe(w.filePath(QStringLiteral("pc/build/aot/inkypaint-aot-run") + kExe));
    if (!exe.isFile() || !exe.isExecutable()) return false;
    if (!QFileInfo(w.filePath(QStringLiteral("pc/linked/modules.tsv"))).isFile()) return false;
    if (!QFileInfo(w.filePath(QStringLiteral("extract/RomFS.img"))).isFile()) return false;
    QString spvDir = w.filePath(QStringLiteral("pc-spv-light"));
    if (!QFileInfo(spvDir).isDir()) {
        spvDir = w.filePath(QStringLiteral("pc-spv"));
        if (!QFileInfo(spvDir).isDir()) return false;
    }
    // O(1) check: stop on the very first .spv file instead of enumerating/sorting 20,000+ entries.
    QDirIterator it(spvDir, {QStringLiteral("*.spv")}, QDir::Files);
    return it.hasNext();
}

static QString findCheckoutRoot(const QString& startDir) {
    QDir d(startDir);
    for (int depth = 0; depth < 8; ++depth) {
        if (QFileInfo(d.filePath(QStringLiteral("scripts/prepare_pc_title.py"))).isFile() &&
            QFileInfo(d.filePath(QStringLiteral("dm/pc/CMakeLists.txt"))).isFile()) {
            return d.absolutePath();
        }
        if (!d.cdUp()) break;
    }
    return {};
}

QString Bundled::nxnativeRoot() {
    const QString env = qEnvironmentVariable("INKYPAINT_NXNATIVE_ROOT");
    if (!env.isEmpty() && QFileInfo(env).isDir()) return QDir::cleanPath(env);
    static const QString cached = []() -> QString {
        const QString appDir = QCoreApplication::applicationDirPath();
        if (!appDir.isEmpty()) {
            const QString packaged = QDir(appDir).filePath(QStringLiteral("nxnative"));
            if (QFileInfo(QDir(packaged).filePath(QStringLiteral("scripts/prepare_pc_title.py"))).isFile())
                return QDir::cleanPath(packaged);
            const QString checkout = findCheckoutRoot(appDir);
            if (!checkout.isEmpty()) return checkout;
        }
        return findCheckoutRoot(QDir::currentPath());
    }();
    return cached;
}

QString Bundled::toolchainRoot() {
    const QString env = qEnvironmentVariable("INKYPAINT_TOOLCHAIN_DIR");
    if (!env.isEmpty() && QFileInfo(env).isDir()) return QDir::cleanPath(env);
    static const QString cached = []() -> QString {
        const QString appDir = QCoreApplication::applicationDirPath();
        if (!appDir.isEmpty()) {
            const QString packaged = QDir(appDir).filePath(QStringLiteral("toolchain"));
            if (QFileInfo(QDir(packaged).filePath(QStringLiteral("bin/clang++") + kExe)).isFile())
                return QDir::cleanPath(packaged);
        }
#ifdef Q_OS_WIN
        const QString msys = QStringLiteral("C:/msys64/clang64");
        if (QFileInfo(QDir(msys).filePath(QStringLiteral("bin/clang++.exe"))).isFile()) return msys;
#else
        const QString sysClang = QStandardPaths::findExecutable(QStringLiteral("clang++"));
        if (!sysClang.isEmpty()) {
            QDir d = QFileInfo(sysClang).absoluteDir();
            if (d.cdUp()) return d.absolutePath();
        }
        if (QFileInfo(QStringLiteral("/usr/bin/clang++")).isFile()) return QStringLiteral("/usr");
#endif
        return {};
    }();
    return cached;
}

QString Bundled::toolchainBin() {
    const QString root = toolchainRoot();
    return root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("bin"));
}

QString Bundled::python() {
    static QString cachedBin;
    static QString cachedPython;
    const QString bin = toolchainBin();
    if (!cachedPython.isEmpty() && cachedBin == bin) return cachedPython;
    cachedBin = bin;
    cachedPython.clear();
    if (!bin.isEmpty()) {
        for (const QString& name : {QStringLiteral("python") + kExe, QStringLiteral("python3") + kExe}) {
            const QString p = QDir(bin).filePath(name);
            if (QFileInfo(p).isFile()) {
                cachedPython = p;
                return cachedPython;
            }
        }
    }
    cachedPython = QStandardPaths::findExecutable(QStringLiteral("python3"));
    return cachedPython;
}

QString Bundled::prepareScript() {
    const QString root = nxnativeRoot();
    return root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("scripts/prepare_pc_title.py"));
}

// A checkout carries helper binaries built for other systems (the repository's dmsh_xlate is the
// macOS one). Handing one to the game makes every runtime shader translation fail to start.
static bool isNativeExecutable(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray m = f.read(4);
    if (m.size() < 4) return false;
#if defined(Q_OS_WIN)
    return m.startsWith("MZ");
#elif defined(Q_OS_MACOS)
    const quint32 be = (quint32(uchar(m[0])) << 24) | (quint32(uchar(m[1])) << 16) | (quint32(uchar(m[2])) << 8) | uchar(m[3]);
    return be == 0xcafebabeu || be == 0xfeedfacfu || be == 0xcffaedfeu || be == 0xfeedfaceu || be == 0xcefaedfeu;
#else
    return m == QByteArray("\x7f" "ELF", 4);
#endif
}

static QString findHelperTool(const QString& name, const QStringList& extraRel) {
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList candidates;
    if (!appDir.isEmpty()) {
        candidates << QDir(appDir).filePath(QStringLiteral("tools/") + name + kExe)
                   << QDir(appDir).filePath(name + kExe);
    }
    const QString root = Bundled::nxnativeRoot();
    if (!root.isEmpty()) {
        for (const QString& rel : extraRel) candidates << QDir(root).filePath(rel);
        // A checkout's own build of the helper: package_linux_appimage.py publishes it to
        // <scratch>/linux-helpers/<name>/publish/ (default scratch ../nxnative-scratch, or the
        // portable toolchain's cache). Without it, a mod's shaders (Flexlion's menu) go untranslated.
        const QString published = QStringLiteral("linux-helpers/") + name + QStringLiteral("/publish/") + name + kExe;
        QDir up(root);
        if (up.cdUp()) {
            candidates << up.filePath(QStringLiteral("nxnative-scratch/") + published)
                       << up.filePath(QStringLiteral("nxnative-scratch/") + QString(name).replace('_', '-') + '/' + name + kExe);
        }
        const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
        if (!cache.isEmpty()) candidates << QDir(cache).filePath(QStringLiteral("inkypaint-linux-portable/") + published);
    }
    for (const QString& c : candidates) {
        if (QFileInfo(c).isFile() && isNativeExecutable(c)) return QDir::cleanPath(c);
    }
    return {};
}

QString Bundled::nxExtract() {
    return findHelperTool(QStringLiteral("nx_extract"), {QStringLiteral("dm/tools/nx_extract_bin/nx_extract") + kExe});
}

QString Bundled::dmshXlate() {
    return findHelperTool(QStringLiteral("dmsh_xlate"), {QStringLiteral("dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate") + kExe});
}

QString Bundled::defaultProfile() {
    const QString root = nxnativeRoot();
    return root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("dm/games/") + Game::titleID + QStringLiteral("/game.tsv"));
}

QString Bundled::iconPacksDir() {
    const QString env = qEnvironmentVariable("INKYPAINT_ICON_PACKS_DIR");
    if (!env.isEmpty() && QFileInfo(env).isDir()) return QDir::cleanPath(env);
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        const QString beside = QDir(appDir).filePath(QStringLiteral("icon-packs"));
        if (QFileInfo(beside).isDir()) return QDir::cleanPath(beside);
    }
    const QString root = nxnativeRoot();
    if (!root.isEmpty()) {
        const QString distPacks = QDir(root).filePath(QStringLiteral("dist/launcher/icon-packs"));
        if (QFileInfo(distPacks).isDir()) return QDir::cleanPath(distPacks);
    }
    return {};
}

bool Bundled::isComplete() {
    return QFileInfo(python()).isFile() &&
           QFileInfo(prepareScript()).isFile() &&
           !toolchainBin().isEmpty();
}

QString Bundled::missingDescription() {
    QStringList missing;
    if (!QFileInfo(python()).isFile()) missing << QStringLiteral("Python");
    if (!QFileInfo(prepareScript()).isFile()) missing << QStringLiteral("nxnative scripts");
    if (toolchainBin().isEmpty()) missing << QStringLiteral("Clang/CMake toolchain");
    return missing.join(QStringLiteral(", "));
}

QProcessEnvironment Bundled::environment(bool grid0Stdin) {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifndef Q_OS_WIN
    // When running inside a Linux AppImage, strip the AppImage mount from LD_LIBRARY_PATH
    // and Python/OpenSSL env vars so tools and the compiled game never pick up the AppImage's
    // bundled Qt/OpenSSL/libstdc++ libraries.
    const QString appDir = env.value(QStringLiteral("APPDIR"));
    QStringList appPrefixes;
    if (!appDir.isEmpty()) {
        appPrefixes << QDir::cleanPath(appDir);
        const QString canon = QFileInfo(appDir).canonicalFilePath();
        if (!canon.isEmpty() && !appPrefixes.contains(canon)) appPrefixes << canon;
    }
    auto isAppImagePath = [&](const QString& p) -> bool {
        if (p.isEmpty()) return false;
        if (p.contains(QStringLiteral("/.mount_"))) return true;
        for (const QString& pref : appPrefixes) {
            if (p == pref || p.startsWith(pref + QLatin1Char('/'))) return true;
        }
        return false;
    };
    const QString ld = env.value(QStringLiteral("LD_LIBRARY_PATH"));
    if (!ld.isEmpty()) {
        QStringList kept;
        for (const QString& part : ld.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
            if (!isAppImagePath(part)) kept << part;
        }
        if (kept.isEmpty()) env.remove(QStringLiteral("LD_LIBRARY_PATH"));
        else env.insert(QStringLiteral("LD_LIBRARY_PATH"), kept.join(QLatin1Char(':')));
    }
    for (const QString& var : {QStringLiteral("PYTHONHOME"), QStringLiteral("PYTHONPATH"),
                               QStringLiteral("SSL_CERT_FILE"), QStringLiteral("SSL_CERT_DIR"),
                               QStringLiteral("OPENSSL_CONF")}) {
        if (isAppImagePath(env.value(var))) env.remove(var);
    }
#endif
    const QString bin = toolchainBin();
    if (!bin.isEmpty()) {
        const QString cur = env.value(QStringLiteral("PATH"));
#ifdef Q_OS_WIN
        env.insert(QStringLiteral("PATH"), QDir::toNativeSeparators(bin) + QLatin1Char(';') + cur);
#else
        if (bin != QStringLiteral("/usr/bin") && bin != QStringLiteral("/usr/local/bin")) {
            env.insert(QStringLiteral("PATH"), bin + QLatin1Char(':') + cur);
        }
#endif
    }
    if (grid0Stdin) env.insert(QStringLiteral("INKYPAINT_GRID0_STDIN"), QStringLiteral("1"));
    else env.remove(QStringLiteral("INKYPAINT_GRID0_STDIN"));
    return env;
}

qint64 freeSpace(const QString& path) {
    QString p = path;
    while (!p.isEmpty() && !QFileInfo::exists(p)) {
        const QString up = QFileInfo(p).absolutePath();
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

#ifndef Q_OS_WIN
static QProcessEnvironment cleanHostEnvironment() {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const QString appDir = env.value(QStringLiteral("APPDIR"));
    QStringList appPrefixes;
    if (!appDir.isEmpty()) {
        appPrefixes << QDir::cleanPath(appDir);
        const QString canon = QFileInfo(appDir).canonicalFilePath();
        if (!canon.isEmpty() && !appPrefixes.contains(canon)) appPrefixes << canon;
    }
    auto isAppImagePath = [&](const QString& p) -> bool {
        if (p.isEmpty()) return false;
        if (p.contains(QStringLiteral("/.mount_"))) return true;
        for (const QString& pref : appPrefixes) {
            if (p == pref || p.startsWith(pref + QLatin1Char('/'))) return true;
        }
        return false;
    };
    for (const QString& listVar : {QStringLiteral("LD_LIBRARY_PATH"), QStringLiteral("PATH")}) {
        const QString val = env.value(listVar);
        if (val.isEmpty()) continue;
        QStringList kept;
        for (const QString& part : val.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
            if (!isAppImagePath(part)) kept << part;
        }
        if (kept.isEmpty()) env.remove(listVar);
        else env.insert(listVar, kept.join(QLatin1Char(':')));
    }
    for (const QString& var : {
             QStringLiteral("QT_PLUGIN_PATH"),
             QStringLiteral("QML_IMPORT_PATH"),
             QStringLiteral("QML2_IMPORT_PATH"),
             QStringLiteral("QT_QPA_PLATFORM_PLUGIN_PATH"),
             QStringLiteral("PYTHONHOME"),
             QStringLiteral("PYTHONPATH"),
             QStringLiteral("SSL_CERT_FILE"),
             QStringLiteral("SSL_CERT_DIR"),
             QStringLiteral("OPENSSL_CONF"),
             QStringLiteral("APPDIR"),
             QStringLiteral("APPIMAGE"),
             QStringLiteral("ARGV0"),
             QStringLiteral("OWD"),
         }) {
        env.remove(var);
    }
    if (env.contains(QStringLiteral("INKYPAINT_ORIG_QT_QPA_PLATFORMTHEME"))) {
        const QString orig = env.value(QStringLiteral("INKYPAINT_ORIG_QT_QPA_PLATFORMTHEME"));
        env.remove(QStringLiteral("INKYPAINT_ORIG_QT_QPA_PLATFORMTHEME"));
        if (orig.isEmpty()) env.remove(QStringLiteral("QT_QPA_PLATFORMTHEME"));
        else env.insert(QStringLiteral("QT_QPA_PLATFORMTHEME"), orig);
    }
    return env;
}

static bool launchDetachedClean(const QString& program, const QStringList& args) {
    const QString exe = QStandardPaths::findExecutable(program);
    if (exe.isEmpty()) return false;
    QProcess proc;
    proc.setProgram(exe);
    proc.setArguments(args);
    proc.setProcessEnvironment(cleanHostEnvironment());
    return proc.startDetached();
}
#endif

void openExternalUrl(const QUrl& url) {
    if (!url.isValid()) return;
#if defined(Q_OS_LINUX)
    const QString target = url.isLocalFile() ? url.toLocalFile() : url.toString();
    if (launchDetachedClean(QStringLiteral("xdg-open"), {target})) return;
    if (launchDetachedClean(QStringLiteral("gio"), {QStringLiteral("open"), target})) return;
    if (launchDetachedClean(QStringLiteral("kde-open"), {target})) return;
#endif
    QDesktopServices::openUrl(url);
}

void revealInFileManager(const QString& path) {
#ifdef Q_OS_WIN
    if (QFileInfo::exists(path)) {
        const QFileInfo fi(path);
        if (fi.isDir())
            QProcess::startDetached(QStringLiteral("explorer.exe"), {QDir::toNativeSeparators(path)});
        else
            QProcess::startDetached(QStringLiteral("explorer.exe"),
                                    {QStringLiteral("/select,") + QDir::toNativeSeparators(path)});
        return;
    }
#elif defined(Q_OS_LINUX)
    QString target = path;
    const QFileInfo tf(target);
    if (tf.exists() && !tf.isDir()) {
        target = tf.absolutePath();
    } else {
        while (!target.isEmpty() && !QFileInfo::exists(target)) {
            const QString up = QFileInfo(target).absolutePath();
            if (up == target) break;
            target = up;
        }
    }
    if (!target.isEmpty()) {
        openExternalUrl(QUrl::fromLocalFile(target));
        return;
    }
#endif
    QFileInfo f(path);
    QDesktopServices::openUrl(QUrl::fromLocalFile(f.isDir() ? path : f.absolutePath()));
}
