// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "appmodel.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QSettings>
#include <QTimer>

AppModel::AppModel(QObject* parent) : QObject(parent) {
    QSettings s;
    paths_.data = s.value("dataFolder").toString();
    if (paths_.data.isEmpty()) {
        const QString found = GamePaths::discoverExistingPrepared();
        paths_.data = found.isEmpty() ? GamePaths::defaultData() : found;
    }
    hide_ = s.value("hideWhilePlaying", true).toBool();
    discord_ = s.value("discordPresence", true).toBool();
    cachedLastPlayed_ = s.value("lastPlayed").toDateTime();

    cachedToolchainReady_ = Bundled::isComplete();
#ifdef Q_OS_WIN
    cachedToolchainStatus_ = cachedToolchainReady_
        ? QStringLiteral("Bundled compiler & tools ready (no MSYS2 required).")
        : QStringLiteral("Bundled tools missing: ") + Bundled::missingDescription();
#else
    cachedToolchainStatus_ = cachedToolchainReady_
        ? QStringLiteral("Compiler & tools ready.")
        : QStringLiteral("Missing build tools: ") + Bundled::missingDescription();
#endif

    {
        QString logoPath = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("splatoon3-logo.png"));
        if (!QFileInfo::exists(logoPath)) logoPath = qEnvironmentVariable("INKYPAINT_LOGO");
        if (!logoPath.isEmpty() && QFileInfo::exists(logoPath)) cachedLogo_ = QUrl::fromLocalFile(logoPath);
    }

    settings_.setPath(paths_.settings());
    online_.setSettings(&settings_);
    online_.setGamePaths(paths_);
    refreshCachedState(true);
    if (!cachedPrepared_) pane_ = "files";

    connect(&preparer_, &Preparer::finished, this, [this] {
        if (preparer_.phase() == "done") {
            if (Grid0Patches::compiledIn(paths_)) online_.patches()->recompiled();
            if (setupOnline_ && online_.signedIn()) online_.setPlaysOnline(true);
        }
        setupOnline_ = false;
        refresh();
    });
    connect(&online_, &OnlineModel::changed, this, [this] {
        if (setupStep_ == "askingOnline" && online_.signedIn()) prepareWithPatches();
    });
    connect(online_.patches(), &Grid0Patches::changed, this, [this] {
        const bool need = online_.patches()->needsRecompile(paths_);
        if (need != cachedPatchesNeedRecompile_) {
            cachedPatchesNeedRecompile_ = need;
            emit changed();
        }
    });
}

bool AppModel::refreshCachedState(bool includeSpace) {
    const QString work = paths_.workDir();
    const QString disp = displayPath(work);
    const bool prep = paths_.isPrepared();
    const bool ext = paths_.isExtracted();
    const bool needRecompile = prep && online_.patches()->needsRecompile(paths_);

    QString space = cachedSpaceLine_;
    if (includeSpace || !prep || space.isEmpty()) {
        const qint64 free = freeSpace(work);
        space = (free < 0)
            ? QStringLiteral("Needs about 15 GB.")
            : "Needs about 15 GB, " + QLocale().formattedDataSize(free, 1, QLocale::DataSizeTraditionalFormat) + " free.";
    }

    const bool dirty = (work != cachedWorkDir_) || (disp != cachedDataFolder_) ||
                       (prep != cachedPrepared_) || (ext != cachedExtracted_) ||
                       (needRecompile != cachedPatchesNeedRecompile_) || (space != cachedSpaceLine_);
    cachedWorkDir_ = work;
    cachedDataFolder_ = disp;
    cachedPrepared_ = prep;
    cachedExtracted_ = ext;
    cachedPatchesNeedRecompile_ = needRecompile;
    cachedSpaceLine_ = space;
    lastRefresh_.restart();
    return dirty;
}

void AppModel::setPane(const QString& pane) {
    if (pane_ == pane) return;
    pane_ = pane;
    emit paneChanged();
}

bool AppModel::gamingMode() const {
    return QCoreApplication::arguments().contains("--gaming-mode")
        || qEnvironmentVariable("STEAM_GAMEPADUI") == "1";
}

QString AppModel::statusLine() const {
    if (launching_) return QStringLiteral("Signing in to GRID0+…");
    if (playing()) return "Playing since " + QLocale().toString(started_.time(), QLocale::ShortFormat);
    if (!cachedPrepared_) return QStringLiteral("Not set up yet");
    if (!cachedLastPlayed_.isValid()) return QStringLiteral("Ready to play (nxnative Vulkan)");
    const qint64 days = cachedLastPlayed_.date().daysTo(QDate::currentDate());
    return days == 0 ? "Last played today" : days == 1 ? "Last played yesterday" : QString("Last played %1 days ago").arg(days);
}

void AppModel::setDiscordPresence(bool on) {
    discord_ = on;
    QSettings().setValue("discordPresence", on);
    emit changed();
}

#ifndef INKYPAINT_VERSION
#define INKYPAINT_VERSION "0.4.0-nxnative"
#endif

QString AppModel::version() { return QStringLiteral(INKYPAINT_VERSION); }

QString AppModel::presenceFile() const {
    const QString w = cachedWorkDir_.isEmpty() ? paths_.workDir() : cachedWorkDir_;
    return QDir(w).filePath(paths_.titleID + QStringLiteral(".presence.json"));
}

void AppModel::answerQuit(bool close) {
    if (close) stop();
    else if (hide_ && game_) emit minimizeRequested();
}

void AppModel::setHideWhilePlaying(bool on) {
    hide_ = on;
    QSettings().setValue("hideWhilePlaying", on);
    emit changed();
}

void AppModel::useDataFolder(const QString& folder) {
    const QUrl u(folder);
    const QString path = u.isLocalFile() ? u.toLocalFile() : folder;
    paths_.data = QDir::cleanPath(path);
    settings_.setPath(paths_.settings());
    online_.setGamePaths(paths_);
    QSettings().setValue("dataFolder", paths_.data);
    refreshCachedState(true);
    emit changed();
}

void AppModel::autoFindLocalGame() {
    const QString found = GamePaths::discoverExistingPrepared();
    if (!found.isEmpty()) useDataFolder(found);
}

void AppModel::refresh() {
    settings_.reload();
    online_.setGamePaths(paths_);
    if (refreshCachedState(false)) emit changed();
}

void AppModel::refreshOnFocus() {
    if (lastRefresh_.isValid() && lastRefresh_.elapsed() < 5000) return;
    refresh();
}

void AppModel::prepare() {
    preparer_.start(&sources_, paths_, false, online_.signedIn() || Grid0Patches::installed(paths_));
}

void AppModel::recompile() {
    if (playing() || preparer_.running() || setupStep_ != "idle") return;
    setPane("files");
    preparer_.reset();
    preparer_.start(&sources_, paths_, true, online_.signedIn() || Grid0Patches::installed(paths_));
}

void AppModel::revealGameLog() {
    if (!launchLog_.isEmpty() && QFileInfo::exists(launchLog_)) revealInFileManager(launchLog_);
    else revealInFileManager(GamePaths::logs());
}

void AppModel::revealSaveLocation() {
    saveNote_.clear();
    const QString saveDir = paths_.saveDir();
    if (!QFileInfo(saveDir).isDir()) {
        saveNote_ = "No save yet. The game will keep its saves in " + displayPath(saveDir) + ".";
    } else {
        revealInFileManager(saveDir);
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
    if (online_.signedIn()) prepareWithPatches();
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

void AppModel::prepareWithPatches() {
    if (setupStep_ == "downloadingPatches" || preparer_.running() || !online_.signedIn()) return;
    setupOnline_ = true;
    setSetupStep("downloadingPatches");
    Grid0Patches* patches = online_.patches();
    auto finish = [this, patches] {
        if (patches->status() == "checking") return;
        disconnect(patchesWait_);
        setSetupStep("idle");
        startPrepare();
    };
    disconnect(patchesWait_);
    patchesWait_ = connect(patches, &Grid0Patches::changed, this, finish);
    patches->update(paths_);
    finish();
}

bool AppModel::configureDirectLaunch(const QString& title, const QString& data) {
    if (title != Game::titleID) return false;
    direct_ = true;
    if (!data.isEmpty()) paths_.data = QDir::cleanPath(data);
    settings_.setPath(paths_.settings());
    online_.setGamePaths(paths_);
    refreshCachedState(false);
    return true;
}

void AppModel::uploadSupportLogs() {
    if (playing() || !online_.signedIn()) return;
    QJsonObject logs;
    if (!launchLog_.isEmpty() && QFileInfo(launchLog_).isFile()) {
        QFile f(launchLog_);
        if (f.open(QIODevice::ReadOnly)) logs.insert("launcher", QString::fromLatin1(f.read(128 * 1024).toBase64()));
    }
    online_.uploadSupportLogs(paths_.titleID, logs);
}

void AppModel::play() {
    if (game_ || launching_ || !prepared() || preparer_.running()) return;
    lastExit_.clear();

    const bool wantOnline = online_.playsOnline() && !online_.devServer();
    if (settings_.raw("grid0") == "1" && !online_.devServer() && !online_.signedIn()) {
        lastExit_ = QStringLiteral("Sign in to GRID0+ in the Online tab before playing online.");
        emit changed();
        if (direct_) emit directLaunchFinished(1);
        return;
    }

    if (wantOnline) {
        launching_ = true;
        emit changed();
        online_.prepareOnlineLaunch(paths_, [this](const QByteArray& stdinPayload, const QString& err,
                                                    const QString& deliveryError) {
            launching_ = false;
            if (!err.isEmpty() || stdinPayload.isEmpty()) {
                lastExit_ = err.isEmpty() ? QStringLiteral("GRID0+ login failed.") : err;
                emit changed();
                if (direct_) emit directLaunchFinished(1);
                return;
            }
            const QString note = deliveryError.isEmpty() ? QStringLiteral("BCAT cache verified.")
                : QStringLiteral("BCAT refresh failed. Reusing available cached files. %1").arg(deliveryError);
            launchGameProcess(stdinPayload, true, note);
        });
        return;
    }

    launchGameProcess({}, online_.devServer());
}

void AppModel::launchGameProcess(const QByteArray& grid0StdinPayload, bool onlineRun, const QString& deliveryNote) {
    QDir().mkpath(GamePaths::logs());
    QDir().mkpath(paths_.saveDir());
    const QString log = QDir(GamePaths::logs()).filePath(
        "game-" + paths_.titleID + "-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz") + ".log");
    launchLog_ = log;
    started_ = {};
    gameOnline_ = onlineRun;

    game_ = new QProcess(this);
    game_->setProgram(paths_.executable());
    QStringList args;
    args << paths_.linkedDir() << QStringLiteral("--boot");
    if (QFileInfo(paths_.profileFile()).isFile()) args << paths_.profileFile();
    game_->setArguments(args);
    game_->setWorkingDirectory(paths_.workDir());

    QProcessEnvironment env = Bundled::environment(!grid0StdinPayload.isEmpty());
    env.insert(QStringLiteral("DM_ROMFS"), paths_.romfs());
    env.insert(QStringLiteral("DM_PC_SHADER_DIR"), paths_.shaderDir());
    env.insert(QStringLiteral("DM_PC_PIPELINE_CACHE"), paths_.pipelineCache());
    env.insert(QStringLiteral("DM_PC_ASYNC_PIPELINES"), settings_.value("async_pipelines") == "0" ? "0" : "1");
    env.insert(QStringLiteral("DM_SAVE"), paths_.saveDir());
    env.insert(QStringLiteral("DM_PC_WINDOW"), QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_FULLSCREEN"), settings_.value("fullscreen") == "1" ? QStringLiteral("1") : QStringLiteral("0"));
    env.insert(QStringLiteral("DM_PC_ASPECT_MODE"), settings_.value("aspect_mode").isEmpty() ? QStringLiteral("dynamic") : settings_.value("aspect_mode"));
    env.insert(QStringLiteral("DM_PC_FPS"), settings_.value("fps_limit").isEmpty() ? QStringLiteral("60") : settings_.value("fps_limit"));
    env.insert(QStringLiteral("DM_PC_PERF_HUD"), settings_.value("perf_overlay") == "1" ? QStringLiteral("1") : QStringLiteral("0"));
    env.insert(QStringLiteral("DM_OPMODE"), settings_.value("operation_mode").isEmpty() ? QStringLiteral("1") : settings_.value("operation_mode"));
    env.insert(QStringLiteral("DM_LANG"), settings_.value("language").isEmpty() ? QStringLiteral("en-US") : settings_.value("language"));

    QString nick = settings_.value("nickname").trimmed();
    if (nick.isEmpty() || nick == "Player") {
        const QString gnick = online_.me().value("nickname").toString().trimmed();
        if (!gnick.isEmpty()) nick = gnick;
    }
    env.insert(QStringLiteral("DM_NICK"), nick.isEmpty() ? QStringLiteral("Player") : nick);

    if (onlineRun) {
        env.insert(QStringLiteral("DM_GRID0_SERVER"),
                   online_.devServer() ? QStringLiteral("127.0.0.1")
                                       : (online_.server().isEmpty() ? Grid0::defaultServer : online_.server()));
        if (!online_.devCaFile().isEmpty()) env.insert(QStringLiteral("DM_GRID0_CA_FILE"), online_.devCaFile());
        env.insert(QStringLiteral("DM_GRID0_FRIENDS"), paths_.friendsFile());
        env.insert(QStringLiteral("DM_GRID0_IMAGES"), paths_.imagesDir());
        env.insert(QStringLiteral("DM_GRID0_BCAT"), paths_.bcatDir());
        env.insert(QStringLiteral("DM_GRID0_BCAT_SYNC"), QStringLiteral("1"));
        if (online_.devServer()) env.insert(QStringLiteral("DM_GRID0_GUEST_NETWORK"), QStringLiteral("1"));
    }

    game_->setProcessEnvironment(env);
    game_->setProcessChannelMode(QProcess::MergedChannels);
    if (!deliveryNote.isEmpty()) {
        QFile launchLog(log);
        if (launchLog.open(QIODevice::WriteOnly))
            launchLog.write("[Launcher GRID0+] " + deliveryNote.toUtf8() + '\n');
    }
    game_->setStandardOutputFile(log, QIODevice::Append);

    connect(game_, &QProcess::finished, this, &AppModel::ended);
    connect(game_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        lastExit_ = "The game couldn't start: " + game_->errorString();
        game_->deleteLater();
        game_ = nullptr;
        gameOnline_ = false;
        emit changed();
        if (direct_) emit directLaunchFinished(1);
    });
    connect(game_, &QProcess::started, this, [this] {
        started_ = QDateTime::currentDateTimeUtc();
    });

    game_->start();
    if (!game_ || !game_->waitForStarted(10000)) return;
    if (!grid0StdinPayload.isEmpty()) game_->write(grid0StdinPayload);
    game_->closeWriteChannel();

    cachedLastPlayed_ = started_.isValid() ? started_ : QDateTime::currentDateTimeUtc();
    QSettings().setValue("lastPlayed", cachedLastPlayed_);
    online_.setGameRunning(true, paths_);
    if (hide_ && !direct_) {
        QTimer::singleShot(1500, this, [this] {
            if (game_) emit minimizeRequested();
        });
    }
    emit changed();
}

void AppModel::stop() {
    stopping_ = game_ != nullptr;
    if (game_) game_->terminate();
    QProcess* p = game_;
    QTimer::singleShot(5000, this, [this, p] {
        if (game_ == p && game_) game_->kill();
    });
}

void AppModel::ended(int status, QProcess::ExitStatus how) {
    online_.setGameRunning(false, paths_);
    gameOnline_ = false;
    const qint64 ran = started_.isValid() ? started_.secsTo(QDateTime::currentDateTimeUtc()) : 0;
    game_->deleteLater();
    game_ = nullptr;
    settings_.reload();
    if (!direct_) emit restoreRequested();
    const bool asked = stopping_;
    stopping_ = false;
    if (!asked && (how == QProcess::CrashExit || (status != 0 && ran < 20))) {
        lastExit_ = QString("The game stopped unexpectedly (status %1). Log: %2").arg(status).arg(displayPath(launchLog_));
    }
    emit changed();
    if (direct_) emit directLaunchFinished(how == QProcess::CrashExit ? 1 : status);
}
