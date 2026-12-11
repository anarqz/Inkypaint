// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "appmodel.h"
#include "inifile.h"
#include "../common/utilities/codegen_rev.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QSettings>
#include <QTimer>

AppModel::AppModel(QObject* parent) : QObject(parent) {
    QSettings s;
    paths_.data = s.value("dataFolder", GamePaths::defaultData()).toString();
    if (s.value("selectedGame").toString() == QStringLiteral("0400380020056000"))
        paths_.titleID = QStringLiteral("0400380020056000");
    paths_.sourceFolder = s.value("sourceFolder/" + paths_.titleID).toString();
    paths_.sourcePackage = s.value("sourcePackage/" + paths_.titleID).toString();
    hide_ = s.value("hideWhilePlaying", true).toBool();
    discord_ = s.value("discordPresence", true).toBool();
    customLanguages_ = s.value("custom_languages", false).toBool();
    launcherLanguage_ = s.value("launcher_language", QStringLiteral("en")).toString();
    optimization_ = qBound(0, s.value("recompileOptimization", 3).toInt(), 3);
    profileTiers_ = s.value("recompileProfileTiers", false).toBool();
    branchProfiles_ = s.value("recompileBranchProfiles", true).toBool();
    /* the tiers take the O2 level: a level kept from before they were turned on would apply them to nothing */
    if (profileTiers_ && optimization_ != 2) optimization_ = 2;
    preparer_.setOptimization(optimization_);
    preparer_.setProfileTiers(profileTiers_);
    preparer_.setBranchProfiles(branchProfiles_);
    settings_.setGame(paths_.raiders() ? QStringLiteral("raiders") : QStringLiteral("splatoon3"));
    settings_.setPath(paths_.settings());
    online_.setSettings(&settings_);
    updateLanguage();
    // the game ini's language: a pick in Settings, another game or another data folder (each reloads the file)
    connect(&settings_, &GameSettings::changed, this, &AppModel::updateLanguage);
    if (!paths_.isPrepared()) pane_ = "files";
    connect(&preparer_, &Preparer::finished, this, [this] {
        refresh();
        mods_.refresh(); // a recompile takes the code mods in
        if (preparer_.phase() == "done") {
            if (LinkSolPatches::compiledIn(paths_)) online_.patches()->recompiled();
            if (setupOnline_ && online_.signedIn()) online_.setPlaysOnline(true);
        }
        setupOnline_ = false;
    });
    // signing in from the question goes straight on to the patches and the setup
    connect(&online_, &OnlineModel::changed, this, [this] {
        if (setupStep_ == "askingOnline" && online_.signedIn()) prepareWithPatches();
    });
    connect(&preparer_, &Preparer::changed, this, &AppModel::changed);
    connect(&online_, &OnlineModel::changed, this, &AppModel::changed);
}

void AppModel::setPane(const QString& pane) {
    if (pane_ == pane) return;
    pane_ = pane;
    emit paneChanged();
}

bool AppModel::gamingMode() const {
    return QCoreApplication::arguments().contains("--gaming-mode")
        || !qEnvironmentVariableIsEmpty("GAMESCOPE_WAYLAND_DISPLAY")
        || qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains("gamescope", Qt::CaseInsensitive)
        || qEnvironmentVariable("STEAM_GAMEPADUI") == "1";
}

QString AppModel::statusLine() const {
    if (playing()) return tr("Playing since %1").arg(QLocale().toString(started_.time(), QLocale::ShortFormat));
    if (!prepared()) return tr("Not set up yet");
    QDateTime last = QSettings().value("lastPlayed").toDateTime();
    if (!last.isValid()) return tr("Ready to play");
    qint64 days = last.date().daysTo(QDate::currentDate());
    return days == 0 ? tr("Last played today") : days == 1 ? tr("Last played yesterday") : tr("Last played %1 days ago").arg(days);
}

QString AppModel::spaceLine() const {
    qint64 free = freeSpace(paths_.data);
    if (free < 0) return tr("Needs about 13 GB.");
    return tr("Needs about 13 GB, %1 free.").arg(QLocale().formattedDataSize(free, 1, QLocale::DataSizeTraditionalFormat));
}

void AppModel::setRecompileOptimization(int level) {
    level = qBound(0, level, 3);
    if (level == optimization_) return;
    optimization_ = level;
    QSettings().setValue("recompileOptimization", level);
    preparer_.setOptimization(level);
    emit changed();
}

void AppModel::setRecompileProfileTiers(bool on) {
    if (on == profileTiers_) return;
    profileTiers_ = on;
    QSettings().setValue("recompileProfileTiers", on);
    preparer_.setProfileTiers(on);
    // the tiers take the O2 level, so the slider shows it without a choice while they are on
    if (on) setRecompileOptimization(2);
    emit changed();
}

void AppModel::setRecompileBranchProfiles(bool on) {
    if (on == branchProfiles_) return;
    branchProfiles_ = on;
    QSettings().setValue("recompileBranchProfiles", on);
    preparer_.setBranchProfiles(on);
    emit changed();
}

QVariantList AppModel::launcherLanguages() {
    // each by its own name, never translated
    static const char* const table[][2] = {
        {"en", "English"}, {"ja", "日本語"}, {"fr", "Français"}, {"fr-CA", "Français (Canada)"}, {"de", "Deutsch"},
        {"it", "Italiano"}, {"es", "Español"}, {"es-419", "Español (Latinoamérica)"}, {"nl", "Nederlands"},
        {"pt", "Português"}, {"pt-BR", "Português (Brasil)"}, {"ru", "Русский"}, {"ko", "한국어"},
        {"zh-Hans", "简体中文"}, {"zh-Hant", "繁體中文"}};
    QVariantList out;
    for (const auto& row : table)
        out.append(QVariantMap{{"value", QString::fromLatin1(row[0])}, {"label", QString::fromUtf8(row[1])}});
    return out;
}

QString AppModel::catalogFor(const QString& iniLanguage) {
    // the runtime's 18 language values (src/nx/runtime/settings.txt), in order
    static const char* const codes[] = {"ja", "en", "fr", "de", "it", "es", "zh-Hans", "ko", "nl", "pt", "ru",
                                        "zh-Hant", "en", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"};
    bool ok = false;
    int i = iniLanguage.toInt(&ok);
    return ok && i >= 0 && i < int(sizeof codes / sizeof *codes) ? QString::fromLatin1(codes[i]) : QStringLiteral("en");
}

void AppModel::updateLanguage() {
    QString code = customLanguages_ ? launcherLanguage_ : catalogFor(settings_.value(QStringLiteral("language")));
    if (code == language_) return;
    language_ = code;
    emit languageChanged();
    emit changed(); // the text that C++ makes (the status line) is made again in the new language
}

void AppModel::setCustomLanguages(bool on) {
    if (on == customLanguages_) return;
    QSettings s;
    if (on) { // the launcher keeps the language it shows now: nothing changes on screen
        launcherLanguage_ = language_;
        s.setValue("launcher_language", launcherLanguage_);
    }
    customLanguages_ = on;
    s.setValue("custom_languages", on);
    emit languageSettingsChanged();
    updateLanguage();
}

void AppModel::setLauncherLanguage(const QString& code) {
    if (code == launcherLanguage_) return;
    launcherLanguage_ = code;
    QSettings().setValue("launcher_language", code);
    emit languageSettingsChanged();
    updateLanguage();
}

void AppModel::setDiscordPresence(bool on) {

    discord_ = on;
    QSettings().setValue("discordPresence", on);
    emit changed();
}

#ifndef INKYPAINT_VERSION
#define INKYPAINT_VERSION "0.0.0"
#endif

QString AppModel::version() { return QStringLiteral(INKYPAINT_VERSION); }

QString AppModel::presenceFile() const {
    QString log = paths_.gameLog();
    return log.left(log.size() - int(qstrlen(".log"))) + QStringLiteral(".presence.json");
}

QString AppModel::quitRequestFile() const {
    QString log = paths_.gameLog();
    return log.left(log.size() - int(qstrlen(".log"))) + QStringLiteral(".quit-request");
}

void AppModel::pollQuitRequest() {
    if (!game_ || !QFile::exists(quitRequestFile())) return;
    QFile::remove(quitRequestFile());
    if (askingQuit_) return; // the popup is already open
    askingQuit_ = true;
    if (hide_) emit restoreRequested(); // hidden while playing: the player has to see the question
    emit quitRequested();
}

void AppModel::answerQuit(bool close) {
    askingQuit_ = false;
    if (close) {
        stop();
        return;
    }
    if (hide_ && game_) emit minimizeRequested();
}

void AppModel::setHideWhilePlaying(bool on) {
    hide_ = on;
    QSettings().setValue("hideWhilePlaying", on);
    emit changed();
}

/// The game's own logo, when the launcher was packaged with one (scripts/package-windows.sh copies
/// local/branding/splatoon3-logo.png beside it): nothing of the game's goes into git, so a build without it shows the
/// title in type instead
void AppModel::setGameIndex(int index) {
    if ((index != 0 && index != 1) || index == gameIndex() || playing() || preparer_.running()) return;
    paths_.titleID = index ? QStringLiteral("0400380020056000") : Game::titleID;
    paths_.sourceFolder = QSettings().value("sourceFolder/" + paths_.titleID).toString();
    paths_.sourcePackage = QSettings().value("sourcePackage/" + paths_.titleID).toString();
    QSettings().setValue("selectedGame", paths_.titleID);
    settings_.setGame(paths_.raiders() ? QStringLiteral("raiders") : QStringLiteral("splatoon3"));
    settings_.setPath(paths_.settings());
    preparer_.reset();
    setSetupStep("idle");
    setupOnline_ = false;
    mods_.refresh();
    lastExit_.clear();
    setPane(prepared() ? "play" : "files");
    emit changed();
}

/// The games the launcher can run, each with whether it is set up (recompiled) in the data folder. The game chooser
/// lists them all: a set-up game is played from there, the others are added from it
QVariantList AppModel::games() const {
    QVariantList out;
    for (int i = 0; i < 2; i++) {
        GamePaths p = paths_;
        p.titleID = i ? QStringLiteral("0400380020056000") : Game::titleID;
        out.append(QVariantMap{{"index", i}, {"name", p.name()}, {"version", p.version()},
                               {"installed", p.isPrepared()}, {"selected", i == gameIndex()}});
    }
    return out;
}

int AppModel::installedCount() const {
    int n = 0;
    for (const QVariant& g : games()) n += g.toMap().value("installed").toBool();
    return n;
}

bool AppModel::useDecryptedFolder(const QString& folder) {
    if (!paths_.raiders() || playing() || preparer_.running()) return false;
    const QUrl url(folder);
    const QString path = QDir::cleanPath(url.isLocalFile() ? url.toLocalFile() : folder);
    if (!QFileInfo(QDir(path).filePath("exefs/main")).isFile() ||
        !QFileInfo(QDir(path).filePath("romfs")).isDir()) return false;
    paths_.sourceFolder = path;
    paths_.sourcePackage.clear();
    QSettings().remove("sourcePackage/" + paths_.titleID);
    QSettings().setValue("sourceFolder/" + paths_.titleID, path);
    emit changed();
    return true;
}

bool AppModel::useNupFile(const QString& file) {
    if (!paths_.raiders() || playing() || preparer_.running()) return false;
    QUrl url(file);
    QString path = QFileInfo(url.isLocalFile() ? url.toLocalFile() : file).absoluteFilePath();
    QFile input(path);
    if (QFileInfo(path).suffix().compare("nup", Qt::CaseInsensitive) != 0 || !input.open(QIODevice::ReadOnly)
        || input.read(4) != QByteArray("NUP\1", 4)) return false;
    paths_.sourceFolder.clear();
    paths_.sourcePackage = path;
    QSettings().remove("sourceFolder/" + paths_.titleID);
    QSettings().setValue("sourcePackage/" + paths_.titleID, path);
    preparer_.reset();
    emit changed();
    return true;
}

QUrl AppModel::logo() const {
    if (paths_.raiders()) return {};
    QString path = QDir(QCoreApplication::applicationDirPath()).filePath("splatoon3-logo.png");
    if (!QFileInfo::exists(path)) path = qEnvironmentVariable("INKYPAINT_LOGO");
    return path.isEmpty() || !QFileInfo::exists(path) ? QUrl() : QUrl::fromLocalFile(path);
}

void AppModel::useDataFolder(const QString& folder) {
    QUrl u(folder);
    QString path = u.isLocalFile() ? u.toLocalFile() : folder;
    paths_.data = QDir::cleanPath(path);
    settings_.setGame(paths_.raiders() ? QStringLiteral("raiders") : QStringLiteral("splatoon3"));
    settings_.setPath(paths_.settings());
    if (paths_.data == QDir::cleanPath(GamePaths::defaultData())) QSettings().remove("dataFolder");
    else QSettings().setValue("dataFolder", paths_.data);
    emit changed();
}

void AppModel::refresh() {
    settings_.reload();
    mods_.refresh();
    emit changed();
}

void AppModel::prepare() { preparer_.start(&sources_, paths_); }

void AppModel::installDlc(const QString& file) {
    if (playing() || setupStep_ != "idle") return;
    preparer_.installDlc(file, &sources_, paths_);
}
void AppModel::installDlcs(const QStringList& files) {
    if (playing() || setupStep_ != "idle") return;
    preparer_.installDlcs(files, &sources_, paths_);
}
QString AppModel::recompileReason() const {
#ifdef Q_OS_WIN
    if (prepared()) {
        QFile stamp(QDir(paths_.gameDir()).filePath(paths_.titleID + ".abi"));
        const QByteArray contents = stamp.open(QIODevice::ReadOnly) ? stamp.readAll() : QByteArray();
        if (const char* reason = snx_codegen_recompile_reason(snx_codegen_revision(contents.constData()), 1))
            return QString::fromUtf8(reason);
    }
#endif
    return {};
}

void AppModel::recompile() {
    if (playing() || preparer_.running() || setupStep_ != "idle") return;
    setPane("files");
    preparer_.reset();
    preparer_.start(&sources_, paths_, true);
}

void AppModel::revealSaveLocation() {
    const QString layout = IniFile::load(paths_.settings()).value(QStringLiteral("save_layout"));
    saveNote_.clear();
    for (QString folder : paths_.saveDirectories(layout.isEmpty() ? QStringLiteral("global") : layout)) {
        if (!QFileInfo(folder).isDir()) {
            saveNote_ = tr("No save yet. The game will keep its saves in %1.").arg(displayPath(folder));
            break;
        }
        // the shared folder holds every game's: this game's own save in it, when one user has one
        QStringList own;
        for (const QString& user : QDir(folder).entryList({QStringLiteral("user.*")}, QDir::Dirs | QDir::NoDotAndDotDot))
            if (QFileInfo(QDir(folder).filePath(user + '/' + paths_.titleID)).isDir())
                own << QDir(folder).filePath(user + '/' + paths_.titleID);
        if (own.size() == 1) folder = own.first();
        revealInFileManager(folder);
    }
    emit changed();
}
void AppModel::askRecompile(bool full) {
    if (playing() || preparer_.running() || setupStep_ != "idle" || !recompileAsk_.isEmpty()) return;
    recompileAsk_ = full ? QStringLiteral("full") : QStringLiteral("code");
    emit changed();
}
void AppModel::answerRecompile(bool yes) {
    const QString asked = recompileAsk_;
    if (asked.isEmpty()) return;
    recompileAsk_.clear();
    emit changed();
    if (!yes) return;
    if (asked == "full") requestPrepare();
    else recompile();
}

void AppModel::setSetupStep(const QString& step) {
    if (setupStep_ == step) return;
    setupStep_ = step;
    emit changed();
}
void AppModel::startPrepare() {
    if (preparer_.phase() == "done" || preparer_.phase() == "failed") preparer_.reset();
    prepare();
}
void AppModel::requestPrepare() {
    if (setupStep_ != "idle" || preparer_.running()) return;
    if (paths_.raiders()) startPrepare();
    else if (online_.signedIn()) prepareWithPatches();
    else setSetupStep("askingOnline");
}
void AppModel::prepareOffline() {
    if (setupStep_ != "askingOnline") return;
    setSetupStep("idle");
    setupOnline_ = false;
    startPrepare();
}
void AppModel::cancelSetup() {
    if (setupStep_ == "askingOnline") setSetupStep("idle");
}
/// The patches go where the recompile reads mods from (it never clears them), so they are there before the game is.
/// A failed download doesn't stop the setup: the Online page offers them again, at the cost of a recompile
void AppModel::prepareWithPatches() {
    if (setupStep_ == "downloadingPatches" || preparer_.running() || !online_.signedIn()) return;
    setupOnline_ = true;
    setSetupStep("downloadingPatches");
    LinkSolPatches* patches = online_.patches();
    auto finish = [this, patches] {
        if (patches->status() == "checking") return;
        disconnect(patchesWait_);
        setSetupStep("idle");
        startPrepare();
    };
    disconnect(patchesWait_);
    patchesWait_ = connect(patches, &LinkSolPatches::changed, this, finish);
    patches->update(paths_);
    finish(); // already finished (or already checking, which it waits for)
}

/// The game runs a copy of the runtime named after it (ScarletNX finds the game's code by that name). A newer launcher
/// brings a newer runtime: it is copied over the old one before the game starts
bool AppModel::deployRuntime(QString* error) {
    QString runtime = Bundled::runtime(), target = paths_.executable();
    QFileInfo a(runtime), b(target);
    if (!a.exists()) return true; // a development run without one: the game's own copy
#ifdef Q_OS_WIN
    // its DLLs too (a newer launcher's LLVM), which Windows finds beside the game's copy
    for (const QFileInfo& dll : QDir(a.absolutePath()).entryInfoList({"*.dll"}, QDir::Files)) {
        QString to = QDir(paths_.gameDir()).filePath(dll.fileName());
        QFileInfo have(to);
        if (have.exists() && have.size() == dll.size() && dll.lastModified() <= have.lastModified()) continue;
        QFile::remove(to);
        if (!QFile::copy(dll.filePath(), to)) {
            *error = tr("Couldn't copy %1 into the game's folder. Is the game still running?").arg(dll.fileName());
            return false;
        }
    }
#endif
    if (a.size() == b.size() && a.lastModified() <= b.lastModified()) return true;
    QString tmp = target + ".new";
    QFile::remove(tmp);
    if (!QFile::copy(runtime, tmp)) {
        *error = tr("Couldn't copy the runtime into the game's folder.");
        return false;
    }
    QFile(tmp).setPermissions(QFile(tmp).permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    QFile::remove(target);
    if (!QFile::rename(tmp, target)) {
        *error = tr("Couldn't replace the game's copy of the runtime. Is the game still running?");
        return false;
    }
    return true;
}

static void launchRecord(const QString& log, const QString& message) {
    QFile file(log + ".exit.log");
    if (file.open(QIODevice::WriteOnly | QIODevice::Append))
        file.write((QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs) + " " + message + "\n").toUtf8());
}

void AppModel::uploadSupportLogs() {
    if (playing() || !online_.signedIn()) return;
    const QDir dir(GamePaths::logs());
    const QStringList records = dir.entryList({"game-" + paths_.titleID + "-*.log.exit.log"},
        QDir::Files | QDir::NoSymLinks, QDir::Time);
    QString launcher;
    QDateTime start, end;
    if (!records.isEmpty()) {
        const QString record = dir.filePath(records.first());
        launcher = record.chopped(QString(".exit.log").size());
        QFile file(record);
        if (file.open(QIODevice::ReadOnly))
            start = QDateTime::fromString(QString::fromUtf8(file.readLine(128)).section(' ', 0, 0), Qt::ISODateWithMs);
        end = QFileInfo(record).lastModified();
    }
    const QString runtime = paths_.gameLog();
    const QString threads = QFileInfo(runtime).dir().filePath("threads.txt");
    QJsonObject logs;
    const auto add = [&logs](const QString& kind, const QString& path) {
        const QFileInfo info(path);
        if (!info.isFile() || info.isSymLink()) return;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return;
        constexpr qint64 limit = 128 * 1024, header = 16 * 1024;
        QByteArray data = file.read(file.size() > limit ? header : limit);
        if (file.size() > limit) {
            const QByteArray marker = "\n[Middle of log omitted]\n";
            const auto tail = limit - data.size() - marker.size();
            if (file.seek(file.size() - tail)) data += marker + file.read(tail);
        }
        if (!data.isEmpty()) logs.insert(kind, QString::fromLatin1(data.toBase64()));
    };
    const auto sameRun = [&](const QString& path) {
        const auto modified = QFileInfo(path).lastModified();
        return start.isValid() && modified >= start.addSecs(-1) && modified <= end.addSecs(1);
    };
    if (!launcher.isEmpty()) {
        add("launcher", launcher);
        add("exit", launcher + ".exit.log");
    }
    if (launcher.isEmpty() || sameRun(runtime)) add("runtime", runtime);
    if (sameRun(threads)) add("threads", threads);
    online_.uploadSupportLogs(paths_.titleID, logs);
}

bool AppModel::configureDirectLaunch(const QString& title, const QString& data) {
    if (title != "0100C2500FC20000" && title != "0400380020056000") return false;
    direct_ = true;
    paths_.titleID = title;
    if (!data.isEmpty()) paths_.data = data;
    paths_.sourceFolder = QSettings().value("sourceFolder/" + title).toString();
    paths_.sourcePackage = QSettings().value("sourcePackage/" + title).toString();
    settings_.setGame(paths_.raiders() ? "raiders" : "splatoon3");
    settings_.setPath(paths_.settings());
    return true;
}

void AppModel::play() {
    if (game_ || !prepared() || preparer_.running()) return;
    lastExit_.clear();
    QDir().mkpath(GamePaths::logs());
    const QString log = QDir(GamePaths::logs()).filePath(
        "game-" + paths_.titleID + "-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz") + ".log");
    launchLog_ = log;
    started_ = {};
    launchRecord(log, "Starting game " + paths_.titleID);
    QString why;
    if (!deployRuntime(&why)) {
        launchRecord(log, "Runtime deployment failed: " + why);
        lastExit_ = tr("The game couldn't start: %1").arg(why);
        emit changed();
        return;
    }
    if (settings_.raw("linksol") == "1") {
        if (!online_.signedIn()) {
            lastExit_ = tr("Sign in to LinkSol in the launcher before playing online.");
            launchRecord(log, lastExit_);
            emit changed();
            return;
        }
        online_.setPlaysOnline(true);
    }
    // online, the game signs in to LinkSol itself: the password goes on its stdin, never on its command line or in the
    // game's settings
    QString password = online_.passwordForGame();
    if (settings_.raw("linksol") == "1" && password.isNull()) {
        lastExit_ = tr("Your LinkSol credential is unavailable. Sign in again in the launcher.");
        launchRecord(log, lastExit_);
        emit changed();
        return;
    }
    gameOnline_ = !password.isNull();
    QFile::remove(quitRequestFile()); // a request left by an earlier run is not this one's
    askingQuit_ = false;
    game_ = new QProcess(this);
    game_->setProgram(paths_.executable());
    // the launch setting the runtime documents as "GDB stub": -S opens it on port 1234 without stopping the game
    if (settings_.raw("gdbstub") == "on") game_->setArguments({QStringLiteral("-S")});
    game_->setWorkingDirectory(paths_.gameDir());
    auto environment = Bundled::environment(!password.isNull());
    if (direct_ || gamingMode()) environment.remove("INKYPAINT_LAUNCHER");
    game_->setProcessEnvironment(environment);
    game_->setProcessChannelMode(QProcess::MergedChannels);
    game_->setStandardOutputFile(log);
    connect(game_, &QProcess::finished, this, &AppModel::ended);
    connect(game_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        launchRecord(launchLog_, "Process start failed: " + game_->errorString());
        lastExit_ = tr("The game couldn't start: %1").arg(game_->errorString());
        game_->deleteLater();
        game_ = nullptr;
        emit changed();
        if (direct_) emit directLaunchFinished(1);
    });
    connect(game_, &QProcess::started, this, [this] {
        started_ = QDateTime::currentDateTimeUtc();
        launchRecord(launchLog_, QString("Started PID %1").arg(game_->processId()));
    });
    game_->start();
    if (!game_ || !game_->waitForStarted(10000)) return;
    if (!password.isNull()) game_->write((password + "\n").toUtf8());
    game_->closeWriteChannel();
    QSettings().setValue("lastPlayed", started_);
    if (!direct_ && !gamingMode() && !quitPoll_) {
        quitPoll_ = new QTimer(this);
        quitPoll_->setInterval(250);
        connect(quitPoll_, &QTimer::timeout, this, &AppModel::pollQuitRequest);
    }
    if (quitPoll_) quitPoll_->start();
    if (hide_ && !direct_)
        QTimer::singleShot(1500, this, [this] {
            if (game_) emit minimizeRequested();
        });
    emit changed();
}

void AppModel::stop() {
    stopping_ = game_ != nullptr;
    if (game_) launchRecord(launchLog_, "Launcher requested termination");
    if (game_) game_->terminate(); // Windows: WM_CLOSE to its window, which the runtime takes as quitting
    QProcess* p = game_;
    QTimer::singleShot(5000, this, [this, p] {
        if (game_ == p && game_) {
            launchRecord(launchLog_, "Launcher forced termination after timeout");
            game_->kill();
        }
    });
}

void AppModel::ended(int status, QProcess::ExitStatus how) {
    gameOnline_ = false;
    qint64 ran = started_.isValid() ? started_.secsTo(QDateTime::currentDateTime()) : 0;
    QString result = how == QProcess::CrashExit ? "Abnormal process exit" : "Normal process exit";
#ifdef Q_OS_WIN
    result += QString(", status 0x%1").arg(quint32(status), 8, 16, QLatin1Char('0'));
    if (quint32(status) == 0xc0000005u) result += " (access violation)";
#else
    if (how == QProcess::NormalExit) result += QString(", status %1").arg(status);
    else result += " (signal number unavailable through Qt)";
#endif
    launchRecord(launchLog_, result + QString(", elapsed %1 s, launcher stop requested: %2")
        .arg(ran).arg(stopping_ ? "yes" : "no"));
    game_->deleteLater();
    game_ = nullptr;
    if (quitPoll_) quitPoll_->stop();
    QFile::remove(quitRequestFile());
    askingQuit_ = false;
    settings_.reload();
    if (!direct_) emit restoreRequested();
    // a game that stops by itself within seconds didn't start: say so, with where to look
    bool asked = stopping_;
    stopping_ = false;
    if (!asked && (how == QProcess::CrashExit || (status != 0 && ran < 20)))
        lastExit_ = tr("The game stopped unexpectedly (status %1). Its log is in %2.")
.arg(status).arg(displayPath(launchLog_));
    emit changed();
    if (direct_) emit directLaunchFinished(how == QProcess::CrashExit ? 1 : status);
}
