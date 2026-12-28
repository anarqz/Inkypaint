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

static const QVariantMap defaultAppearance{
    {"primaryInk", QColor("#c42e85")}, {"secondaryInk", QColor("#9154fa")},
    {"highlight", QColor("#ff963e")}, {"background", QColor("#110f18")},
};

static bool knownSkin(const QString& skin) {
    return skin == QLatin1String("ink") || skin == QLatin1String("glass") || skin == QLatin1String("glossy");
}

AppModel::AppModel(QObject* parent) : QObject(parent), mods_(&paths_, &settings_, this) {
    QSettings s;
    appearanceColors_ = defaultAppearance;
    s.beginGroup("Appearance");
    for (auto it = appearanceColors_.begin(); it != appearanceColors_.end(); ++it) {
        const QColor color(s.value(it.key()).toString());
        if (color.isValid() && color.alpha() == 255) it.value() = color;
    }
    const QString skin = s.value("skin").toString();
    if (knownSkin(skin)) skin_ = skin;
    s.endGroup();
    paths_.data = Library::active() ? Library::folder() : s.value("dataFolder").toString();
    if (paths_.data.isEmpty()) {
        const QString found = GamePaths::discoverExistingPrepared();
        paths_.data = found.isEmpty() ? GamePaths::defaultData() : found;
    }
    hide_ = s.value("hideWhilePlaying", true).toBool();
    discord_ = s.value("discordPresence", !Library::active()).toBool();
    customLanguages_ = s.value("custom_languages", false).toBool();
    launcherLanguage_ = s.value("launcher_language", QStringLiteral("en")).toString();
    cachedLastPlayed_ = s.value("lastPlayed").toDateTime();

    cachedToolchainReady_ = Bundled::isComplete();
#ifdef Q_OS_WIN
    cachedToolchainStatus_ = cachedToolchainReady_
        ? uiMessage("Bundled compiler & tools ready (no MSYS2 required).")
        : uiMessage("Bundled tools missing: %1", Bundled::missingDescription());
#else
    const QString tcRoot = Bundled::toolchainRoot();
    const bool bundledLinuxTc = !tcRoot.isEmpty() && tcRoot != QStringLiteral("/usr") && tcRoot != QStringLiteral("/usr/local");
    cachedToolchainStatus_ = cachedToolchainReady_
        ? (bundledLinuxTc ? uiMessage("Bundled portable Linux compiler & tools ready (no system packages required).")
                          : uiMessage("Compiler & tools ready."))
        : uiMessage("Missing build tools: %1", Bundled::missingDescription());
#endif

    {
        QString logoPath = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("splatoon3-logo.png"));
        if (!QFileInfo::exists(logoPath)) logoPath = qEnvironmentVariable("INKYPAINT_LOGO");
        if (!logoPath.isEmpty() && QFileInfo::exists(logoPath)) cachedLogo_ = QUrl::fromLocalFile(logoPath);
    }

    settings_.setPath(paths_.settings());
    online_.setSettings(&settings_);
    online_.setGamePaths(paths_);
    mods_.refresh();
    updateLanguage();
    connect(&settings_, &GameSettings::changed, this, &AppModel::updateLanguage);
    refreshCachedState(true);
    if (!cachedPrepared_) pane_ = "files";

    // Scan for legacy ScarletNX Inkypaint directories once per install and offer safe migration
    // into a separate nxnative folder so users never accidentally launch old ScarletNX binaries.
    if (!Library::active() && !s.value("scarletnx_migration_handled", false).toBool()) {
        scarletCandidate_ = ScarletMigration::detect({}, GamePaths::defaultData());
        if (scarletCandidate_.valid()) {
            scarletMigrationPrompt_ = true;
        }
    }

    connect(&preparer_, &Preparer::finished, this, [this] {
        if (preparer_.phase() == "failed" && preparer_.damagedCount() > 0 && !damagedAsk_) {
            damagedAsk_ = true;
            emit changed();
        }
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
        mods_.refresh();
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
    int damaged = 0;
    if (sampleDamaged_) damaged = 44;
    else if (QFile record(damagedRecord()); ext && record.open(QIODevice::ReadOnly))
        while (!record.atEnd()) damaged += record.readLine().trimmed().isEmpty() ? 0 : 1;

    // The runtime signs in to LinkSol, and the LinkSol patches exist, only for Grid0::supportedBuilds:
    // any other build starts offline (dm/pc/aot/runtime/account_local.cpp), so say so before it does.
    const QString buildId = (prep || ext) ? paths_.detectedBuildId() : QString();
    const bool buildChanged = buildId != cachedBuildId_;
    if (buildChanged) {
        cachedBuildId_ = buildId;
        cachedUnsupportedBuild_ = (buildId.isEmpty() || !Library::plugins().isEmpty() || Grid0::supportedBuilds.contains(buildId)) ? UiMessage()
            : uiMessage("This install is Splatoon 3 %1 (build %2). LinkSol online play works only with update 12.0.1 or 11.3.0, so the game starts offline. To play online, set up again from the 12.0.1 update NSP.",
                        paths_.version(), buildId.left(8));
    }

    QString space = cachedSpaceLine_;
    if (includeSpace || !prep || space.isEmpty()) {
        const qint64 free = freeSpace(work);
        space = (free < 0)
            ? tr("Needs about 15 GB.")
            : tr("Needs about 15 GB, %1 free.").arg(QLocale().formattedDataSize(free, 1, QLocale::DataSizeTraditionalFormat));
    }

    const bool dirty = buildChanged || (work != cachedWorkDir_) || (disp != cachedDataFolder_) ||
                       (prep != cachedPrepared_) || (ext != cachedExtracted_) ||
                       (needRecompile != cachedPatchesNeedRecompile_) || (space != cachedSpaceLine_) || (damaged != cachedDamaged_);
    cachedDamaged_ = damaged;
    cachedWorkDir_ = work;
    cachedDataFolder_ = disp;
    cachedPrepared_ = prep;
    cachedExtracted_ = ext;
    cachedPatchesNeedRecompile_ = needRecompile;
    cachedSpaceLine_ = space;
    lastRefresh_.restart();
    return dirty;
}

void AppModel::setAppearanceColor(const QString& name, QColor color) {
    if (!defaultAppearance.contains(name) || !color.isValid()) return;
    color.setAlpha(255);
    if (appearanceColors_.value(name).value<QColor>() == color) return;
    appearanceColors_[name] = color;
    QSettings().setValue("Appearance/" + name, color.name());
    emit appearanceChanged();
}

void AppModel::setSkin(const QString& skin) {
    if (!knownSkin(skin) || skin_ == skin) return;
    skin_ = skin;
    QSettings().setValue("Appearance/skin", skin);
    emit appearanceChanged();
}

void AppModel::resetAppearance() {
    QSettings s;
    for (auto it = defaultAppearance.begin(); it != defaultAppearance.end(); ++it) {
        appearanceColors_[it.key()] = it.value();
        s.remove("Appearance/" + it.key());
    }
    emit appearanceChanged();
}

void AppModel::setPane(const QString& pane) {
    if (pane_ == pane) return;
    pane_ = pane;
    emit paneChanged();
}

bool AppModel::gamingMode() const {
    return QCoreApplication::arguments().contains("--gaming-mode")
        || qEnvironmentVariable("STEAM_GAMEPADUI") == "1"
        || (Library::active() && qEnvironmentVariable("RECOMPLAUNCHER_MODE") == "bigpicture");
}

QString AppModel::statusLine() const {
    if (launching_) return tr("Signing in to LinkSol…");
    if (playing()) return tr("Playing since %1").arg(QLocale().toString(started_.time(), QLocale::ShortFormat));
    if (!cachedPrepared_) return tr("Not set up yet");
    if (!cachedLastPlayed_.isValid()) return tr("Ready to play");
    const qint64 days = cachedLastPlayed_.date().daysTo(QDate::currentDate());
    return days == 0 ? tr("Last played today") : days == 1 ? tr("Last played yesterday") : tr("Last played %1 days ago").arg(days);
}

void AppModel::setDiscordPresence(bool on) {
    discord_ = on;
    QSettings().setValue("discordPresence", on);
    emit changed();
}

void AppModel::setCustomLanguages(bool on) {
    if (customLanguages_ == on) return;
    customLanguages_ = on;
    QSettings().setValue("custom_languages", on);
    emit languageSettingsChanged();
    updateLanguage();
}

void AppModel::setLauncherLanguage(const QString& code) {
    if (launcherLanguage_ == code) return;
    launcherLanguage_ = code;
    QSettings().setValue("launcher_language", code);
    emit languageSettingsChanged();
    updateLanguage();
}

QVariantList AppModel::launcherLanguages() {
    auto opt = [](const char* code, const char* label) {
        return QVariantMap{{"value", QString::fromLatin1(code)}, {"label", QString::fromUtf8(label)}};
    };
    return {
        opt("en", "English"),
        opt("ja", "日本語"),
        opt("fr", "Français"),
        opt("fr-CA", "Français (Canada)"),
        opt("de", "Deutsch"),
        opt("es", "Español"),
        opt("es-419", "Español (Latinoamérica)"),
        opt("it", "Italiano"),
        opt("nl", "Nederlands"),
        opt("ru", "Русский"),
        opt("ko", "한국어"),
        opt("zh-Hans", "简体中文"),
        opt("zh-Hant", "繁體中文"),
        opt("pt-BR", "Português (Brasil)"),
        opt("pt", "Português"),
    };
}

QString AppModel::catalogFor(const QString& iniLanguage) {
    const QString v = iniLanguage.trimmed();
    if (v.isEmpty() || v.startsWith(QStringLiteral("en"), Qt::CaseInsensitive)) return QStringLiteral("en");
    if (v == "ja" || v == "0") return QStringLiteral("ja");
    if (v == "fr-CA" || v == "12") return QStringLiteral("fr-CA");
    if (v.startsWith("fr") || v == "2") return QStringLiteral("fr");
    if (v.startsWith("de") || v == "3") return QStringLiteral("de");
    if (v.startsWith("it") || v == "4") return QStringLiteral("it");
    if (v == "es-419" || v == "13") return QStringLiteral("es-419");
    if (v.startsWith("es") || v == "5") return QStringLiteral("es");
    if (v == "zh-Hant" || v == "zh-TW" || v == "11" || v == "16") return QStringLiteral("zh-Hant");
    if (v.startsWith("zh") || v == "6" || v == "15") return QStringLiteral("zh-Hans");
    if (v.startsWith("ko") || v == "7") return QStringLiteral("ko");
    if (v.startsWith("nl") || v == "8") return QStringLiteral("nl");
    if (v == "pt-BR" || v == "17") return QStringLiteral("pt-BR");
    if (v.startsWith("pt") || v == "9") return QStringLiteral("pt");
    if (v.startsWith("ru") || v == "10") return QStringLiteral("ru");
    return QStringLiteral("en");
}

void AppModel::notifyLanguageChanged() {
    settings_.notifyLanguageChanged();
    preparer_.notifyLanguageChanged();
    online_.notifyLanguageChanged();
    mods_.notifyLanguageChanged();
    refreshCachedState(true);
    emit changed();
}

void AppModel::updateLanguage() {
    const QString next = customLanguages_ ? launcherLanguage_ : catalogFor(settings_.value("language"));
    if (next == language_) return;
    language_ = next;
    emit languageChanged();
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
    if (Library::active()) return;
    const QUrl u(folder);
    const QString path = u.isLocalFile() ? u.toLocalFile() : folder;
    paths_.data = QDir::cleanPath(path);
    settings_.setPath(paths_.settings());
    online_.setGamePaths(paths_);
    mods_.refresh();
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
    mods_.refresh();
    if (refreshCachedState(false)) emit changed();
}

void AppModel::refreshOnFocus() {
    if (lastRefresh_.isValid() && lastRefresh_.elapsed() < 5000) return;
    refresh();
}

void AppModel::prepare() {
    preparer_.start(&sources_, paths_, false, online_.signedIn() || Grid0Patches::installed(paths_), settings_.value("mods_off"));
}

void AppModel::recompile() {
    if (playing() || preparer_.running() || setupStep_ != "idle") return;
    setPane("files");
    preparer_.reset();
    preparer_.start(&sources_, paths_, true, online_.signedIn() || Grid0Patches::installed(paths_), settings_.value("mods_off"));
}

void AppModel::revealGameLog() {
    if (!launchLog_.isEmpty() && QFileInfo::exists(launchLog_)) revealInFileManager(launchLog_);
    else revealInFileManager(GamePaths::logs());
}

void AppModel::revealSaveLocation() {
    saveNote_.clear();
    const QString saveDir = paths_.saveDir();
    if (!QFileInfo(saveDir).isDir()) {
        saveNote_ = uiMessage("No save yet. The game will keep its saves in %1.", displayPath(saveDir));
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

QString AppModel::damagedRecord() const {
    return QDir(paths_.extractDir()).filePath(QStringLiteral("damaged-files.txt"));
}

void AppModel::answerDamaged(bool continueAnyway) {
    if (!damagedAsk_) return;
    damagedAsk_ = false;
    emit changed();
    if (!continueAnyway || playing() || preparer_.running()) return;
    // the same preparation again, with the files that fail the hash check written as read (nx_extract --allow-damaged)
    preparer_.reset();
    preparer_.start(&sources_, paths_, false, online_.signedIn() || Grid0Patches::installed(paths_), settings_.value("mods_off"), true);
}

void AppModel::showDamagedAsk() {
    if (damagedAsk_ || preparer_.damagedCount() == 0 || preparer_.phase() != "failed") return;
    damagedAsk_ = true;
    emit changed();
}

void AppModel::useDamagedSample(bool ask) {
    if (ask) preparer_.useDamagedSample();
    else sampleDamaged_ = true;
    refresh();
}

QString AppModel::quitRequestFile() const {
    const QString w = cachedWorkDir_.isEmpty() ? paths_.workDir() : cachedWorkDir_;
    return QDir(w).filePath(paths_.titleID + QStringLiteral(".quit-request"));
}

void AppModel::pollQuitRequest() {
    if (!game_ || !QFile::exists(quitRequestFile())) return;
    QFile::remove(quitRequestFile());
    emit quitRequested();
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
    else if (!Library::plugins().isEmpty()) startPrepare();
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
    if (QFile record(damagedRecord()); record.open(QIODevice::ReadOnly))
        logs.insert("damaged", QString::fromLatin1(record.read(64 * 1024).toBase64()));
    online_.uploadSupportLogs(paths_.titleID, logs);
}

void AppModel::play() {
    if (game_ || launching_ || !prepared() || preparer_.running()) return;
    lastExit_.clear();

    // A build LinkSol does not support starts offline (the Play and Online pages say why):
    // the runtime would reject its sign-in, so do not sign in or show it online.
    // A plugin takes the game online by itself: LinkSol has no part in that start.
    const bool supported = paths_.onlineSupported() && Library::plugins().isEmpty();
    const bool wantOnline = supported && online_.playsOnline() && !online_.devServer();
    if (supported && settings_.raw("grid0") == "1" && !online_.devServer() && !online_.signedIn()) {
        lastExit_ = uiMessage("Sign in to LinkSol in the Online tab before playing online.");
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
                lastExit_ = err.isEmpty() ? uiMessage("LinkSol login failed.") : UiMessage(err);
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

    // A direct launch (a Steam or desktop shortcut) shows no page, so the game log says why it is offline.
    const QString note = (supported || online_.devServer() || settings_.raw("grid0") != "1") ? QString()
        : QStringLiteral("Online play is off: build %1 (%2) is not one LinkSol supports (12.0.1 or 11.3.0).")
              .arg(paths_.detectedBuildId().left(8), paths_.version());
    launchGameProcess({}, online_.devServer() && Library::plugins().isEmpty(), Library::plugins().isEmpty() ? note : QString());
}

void AppModel::launchGameProcess(const QByteArray& grid0StdinPayload, bool onlineRun, const QString& deliveryNote) {
    QDir().mkpath(GamePaths::logs());
    QDir().mkpath(paths_.saveDir());
    QString log = QDir(GamePaths::logs()).filePath(
        "game-" + paths_.titleID + "-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz") + ".log");
    if (Library::active()) { // as launcher_cli.py names them: this game's and the one before it
        log = QDir(GamePaths::logs()).filePath("game.log");
        const QString before = QDir(GamePaths::logs()).filePath("game-before.log");
        if (QFile::exists(log) && (!QFile::exists(before) || QFile::remove(before))) QFile::rename(log, before);
    }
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
    if (QFileInfo(paths_.aocDir()).isDir()) {
        env.insert(QStringLiteral("DM_AOC_DIR"), paths_.aocDir());
    }
    if (const QString iconDir = Bundled::iconPacksDir(); !iconDir.isEmpty()) {
        env.insert(QStringLiteral("DM_ICON_PACKS_DIR"), iconDir);
    }
    env.insert(QStringLiteral("DM_PC_SHADER_DIR"), paths_.shaderDir());
    if (const QString xlate = Bundled::dmshXlate(); !xlate.isEmpty()) {
        env.insert(QStringLiteral("DM_PC_DMSH_XLATE"), xlate);
    }
    env.insert(QStringLiteral("DM_PC_PIPELINE_CACHE"), paths_.pipelineCache());
    env.insert(QStringLiteral("DM_PC_ASYNC_PIPELINES"), settings_.value("async_pipelines") == "0" ? "0" : "1");
    env.insert(QStringLiteral("DM_SAVE"), paths_.saveDir());
    if (QFileInfo(paths_.modsDir()).isDir()) {
        env.insert(QStringLiteral("DM_MODS_DIR"), paths_.modsDir());
        QStringList modsOff = settings_.value("mods_off").split('/', Qt::SkipEmptyParts);
        if (!onlineRun) {
            const auto managed = QDir(paths_.modsDir()).entryList({"grid0plus-*"}, QDir::Dirs);
            modsOff.append(managed);
        }
        if (!modsOff.isEmpty()) env.insert(QStringLiteral("DM_MODS_OFF"), modsOff.join('/'));
    }
    if (!Library::plugins().isEmpty()) env.insert(QStringLiteral("DM_PLUGINS"), Library::plugins().join(','));
    env.insert(QStringLiteral("DM_PC_WINDOW"), QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_FULLSCREEN"), settings_.value("fullscreen") == "1" ? QStringLiteral("1") : QStringLiteral("0"));
    env.insert(QStringLiteral("DM_PC_ASPECT_MODE"), settings_.value("aspect_mode").isEmpty() ? QStringLiteral("dynamic") : settings_.value("aspect_mode"));
    env.insert(QStringLiteral("DM_PC_FPS"), settings_.value("fps_limit").isEmpty() ? QStringLiteral("60") : settings_.value("fps_limit"));
    env.insert(QStringLiteral("DM_PC_PERF_HUD"), settings_.value("perf_overlay") == "1" ? QStringLiteral("1") : QStringLiteral("0"));
    env.insert(QStringLiteral("DM_PC_VSYNC"), settings_.value("vsync") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_PRESENT_FILTER"), settings_.value("presentation_filter") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_TV_RESOLUTION"), settings_.value("tv_resolution").isEmpty() ? QStringLiteral("1080p") : settings_.value("tv_resolution"));
    env.insert(QStringLiteral("DM_PC_SHADOWS"), settings_.value("shadows") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_SHADOW_MAP_SCALE"), settings_.value("shadow_map_scale").isEmpty() ? QStringLiteral("1") : settings_.value("shadow_map_scale"));
    env.insert(QStringLiteral("DM_PC_SHADOW_CASCADES"), settings_.value("shadow_cascades").isEmpty() ? QStringLiteral("0") : settings_.value("shadow_cascades"));
    env.insert(QStringLiteral("DM_PC_BLOOM"), settings_.value("bloom") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_ANTI_ALIASING"), settings_.value("anti_aliasing") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_DOF"), settings_.value("depth_of_field") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_LENS_FLARES"), settings_.value("lens_flares") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_ENV_FX"), settings_.value("field_env_effects") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_VIGNETTE"), settings_.value("vignette") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_FOG"), settings_.value("fog") == "0" ? QStringLiteral("0") : QStringLiteral("1"));
    env.insert(QStringLiteral("DM_PC_LOD_SCALE"), settings_.value("lod_scale").isEmpty() ? QStringLiteral("1") : settings_.value("lod_scale"));
    env.insert(QStringLiteral("DM_PC_ANISOTROPY"), settings_.value("anisotropy").isEmpty() ? QStringLiteral("0") : settings_.value("anisotropy"));
    env.insert(QStringLiteral("DM_PC_TEX_LOD_BIAS"), settings_.value("texture_lod_bias").isEmpty() ? QStringLiteral("0") : settings_.value("texture_lod_bias"));
    const QString gpl = settings_.value("pipeline_libraries");
    if (gpl == "1") env.insert(QStringLiteral("DM_PC_FORCE_PIPELINE_LIBRARIES"), QStringLiteral("1"));
    else if (gpl == "0") env.insert(QStringLiteral("DM_PC_NO_PIPELINE_LIBRARIES"), QStringLiteral("1"));
    const QString pthreads = settings_.value("pipeline_threads");
    if (!pthreads.isEmpty() && pthreads != "0") env.insert(QStringLiteral("DM_PC_PIPE_WORKERS"), pthreads);
    env.insert(QStringLiteral("DM_OPMODE"), settings_.value("operation_mode").isEmpty() ? QStringLiteral("1") : settings_.value("operation_mode"));
    env.insert(QStringLiteral("DM_LANG"), settings_.value("language").isEmpty() ? QStringLiteral("en-US") : settings_.value("language"));
    env.insert(QStringLiteral("DM_WORK_DIR"), paths_.workDir());
    env.insert(QStringLiteral("DM_TITLE_ID"), paths_.titleID);
    env.insert(QStringLiteral("DM_PC_SETTINGS_INI"), paths_.settings());
    env.insert(QStringLiteral("DM_ICON_PACK"), settings_.value("icon_pack").isEmpty() ? QStringLiteral("0") : settings_.value("icon_pack"));
    env.insert(QStringLiteral("DM_ICON_PACK_CUSTOM"), settings_.value("icon_pack_custom"));
    env.insert(QStringLiteral("DM_ICON_PACK_FOLLOW"), settings_.value("icon_pack_follow") == "0" ? QStringLiteral("0") : QStringLiteral("1"));

    // LAN / ZeroTier adapter and network toggle (for The Shoal LAN mode and online play).
    if (settings_.value("network") == "1" || onlineRun) {
        env.insert(QStringLiteral("DM_NETWORK"), QStringLiteral("1"));
    }
    const QString lanAdapter = settings_.value("lan_adapter").trimmed();
    if (!lanAdapter.isEmpty()) {
        env.insert(QStringLiteral("DM_LAN_INTERFACE"), lanAdapter);
    }

    QString nick = settings_.value("nickname").trimmed();
    if (!grid0StdinPayload.isEmpty()) nick = online_.playerName();
    env.insert(QStringLiteral("DM_NICK"), nick.isEmpty() ? QStringLiteral("Player") : nick);

    if (onlineRun) {
        // An old saved setting holds the public server's address; the game needs its name, whose
        // domain is where the plaza drawing upload goes (linksol.doughston.dev).
        QString server = online_.server().isEmpty() ? Grid0::defaultServer : online_.server();
        if (server == Grid0::legacyServer) server = Grid0::defaultServer;
        env.insert(QStringLiteral("DM_GRID0_SERVER"), online_.devServer() ? QStringLiteral("127.0.0.1") : server);
        if (!online_.devCaFile().isEmpty()) env.insert(QStringLiteral("DM_GRID0_CA_FILE"), online_.devCaFile());
        env.insert(QStringLiteral("DM_GRID0_FRIENDS"), paths_.friendsFile());
        env.insert(QStringLiteral("DM_GRID0_IMAGES"), paths_.imagesDir());
        env.insert(QStringLiteral("DM_GRID0_BCAT"), paths_.bcatDir());
        env.insert(QStringLiteral("DM_GRID0_BCAT_SYNC"), QStringLiteral("1"));
        if (online_.devServer()) {
            env.insert(QStringLiteral("DM_GRID0_DEV"), QStringLiteral("1"));
            env.insert(QStringLiteral("DM_GRID0_GUEST_NETWORK"), QStringLiteral("1"));
        }
    }

    if (envHook_) envHook_(env);
    game_->setProcessEnvironment(env);
    game_->setProcessChannelMode(QProcess::MergedChannels);
    if (!deliveryNote.isEmpty()) {
        QFile launchLog(log);
        if (launchLog.open(QIODevice::WriteOnly))
            launchLog.write("[Launcher LinkSol] " + deliveryNote.toUtf8() + '\n');
    }
    game_->setStandardOutputFile(log, QIODevice::Append);

    connect(game_, &QProcess::finished, this, &AppModel::ended);
    connect(game_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        lastExit_ = uiMessage("The game couldn't start: %1", game_->errorString());
        game_->deleteLater();
        game_ = nullptr;
        gameOnline_ = false;
        emit gameEnded();
        emit changed();
        if (direct_) emit directLaunchFinished(1);
    });
    connect(game_, &QProcess::started, this, [this] {
        started_ = QDateTime::currentDateTimeUtc();
    });

    QFile::remove(quitRequestFile());   // a request left by an earlier run is not this one's
    game_->start();
    if (!game_ || !game_->waitForStarted(10000)) return;
    if (!direct_) {
        if (!quitPoll_) {
            quitPoll_ = new QTimer(this);
            quitPoll_->setInterval(250);
            connect(quitPoll_, &QTimer::timeout, this, &AppModel::pollQuitRequest);
        }
        quitPoll_->start();
    }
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

namespace {
// Why the game process ended, for the log: a Windows exit code names deaths that leave no report
// of their own (a fast fail, heap corruption, a stack overflow, abort()); elsewhere a crash is a signal.
QString describeGameExit(int status, QProcess::ExitStatus how) {
#ifdef Q_OS_WIN
    Q_UNUSED(how);
    const quint32 code = static_cast<quint32>(status);
    const char *meaning = nullptr;
    switch (code) {
    case 3u: meaning = "abort()"; break;
    case 0xC0000005u: meaning = "access violation"; break;
    case 0xC000001Du: meaning = "illegal instruction"; break;
    case 0xC00000FDu: meaning = "stack overflow"; break;
    case 0xC0000017u: meaning = "out of memory"; break;
    case 0xC0000374u: meaning = "heap corruption"; break;
    case 0xC0000409u: meaning = "fast fail (security check or a runtime library's fatal error)"; break;
    case 0xC0000602u: meaning = "fail fast exception"; break;
    case 0x40000015u: meaning = "abort() (fatal application exit)"; break;
    case 0xE06D7363u: meaning = "uncaught C++ exception"; break;
    case 0xC0000142u: meaning = "a DLL failed to initialize"; break;
    case 0xC0000135u: meaning = "a DLL was not found"; break;
    default: break;
    }
    QString line = QStringLiteral("exit code 0x%1").arg(code, 8, 16, QLatin1Char('0'));
    if (meaning) line += QStringLiteral(" (%1)").arg(QString::fromLatin1(meaning));
    return line;
#else
    if (how == QProcess::CrashExit) return QStringLiteral("killed by signal %1").arg(status);
    return QStringLiteral("exit status %1").arg(status);
#endif
}
} // namespace

void AppModel::ended(int status, QProcess::ExitStatus how) {
    online_.setGameRunning(false, paths_);
    gameOnline_ = false;
    const qint64 ran = started_.isValid() ? started_.secsTo(QDateTime::currentDateTimeUtc()) : 0;
    game_->deleteLater();
    game_ = nullptr;
    if (quitPoll_) quitPoll_->stop();
    QFile::remove(quitRequestFile());
    const bool asked = stopping_;
    stopping_ = false;
    exitCode_ = asked ? 0 : how == QProcess::CrashExit && status == 0 ? 1 : status;
    emit gameEnded();
    settings_.reload();
    if (!direct_) emit restoreRequested();
    if (!asked && (how == QProcess::CrashExit || status != 0) && !launchLog_.isEmpty()) {
        QFile log(launchLog_);
        if (log.open(QIODevice::Append))
            log.write(QStringLiteral("\n[Launcher] the game ended unexpectedly after %1 s: %2\n")
                          .arg(ran).arg(describeGameExit(status, how)).toUtf8());
    }
    if (!asked && (how == QProcess::CrashExit || (status != 0 && ran < 20))) {
        if (cachedDamaged_ > 0)   // the install was extracted with files that failed the hash check (--allow-damaged): the likeliest cause
            lastExit_ = uiMessage("The game stopped unexpectedly (status %1). %2 files of your game copy failed the hash check when it was prepared; they are the most likely cause. Prepare it again from a good copy of the NSP. Log: %3",
                                  QString::number(status), QString::number(cachedDamaged_), displayPath(launchLog_));
        else
            lastExit_ = uiMessage("The game stopped unexpectedly (status %1). Log: %2", QString::number(status), displayPath(launchLog_));
    }
    emit changed();
    if (direct_) emit directLaunchFinished(how == QProcess::CrashExit ? 1 : status);
}

void AppModel::acceptScarletMigration() {
    if (!scarletMigrationPrompt_ || !scarletCandidate_.valid()) return;
    scarletMigrationError_.clear();
    QString err;
    if (!ScarletMigration::migrate(scarletCandidate_, &err)) {
        scarletMigrationError_ = err;
        emit scarletMigrationChanged();
        return;
    }
    QSettings s;
    s.setValue("scarletnx_migration_handled", true);
    scarletMigrationPrompt_ = false;
    useDataFolder(scarletCandidate_.targetDataDir);
    emit scarletMigrationChanged();
}

void AppModel::dismissScarletMigration() {
    QSettings().setValue("scarletnx_migration_handled", true);
    scarletMigrationPrompt_ = false;
    scarletMigrationError_.clear();
    emit scarletMigrationChanged();
}
