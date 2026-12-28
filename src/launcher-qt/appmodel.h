// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "game.h"
#include "gamesettings.h"
#include "modsmodel.h"
#include "onlinemodel.h"
#include "preparer.h"
#include "scarlet_migration.h"
#include <QDateTime>
#include <QColor>
#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QUrl>

class QTimer;
#include <functional>

class AppModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString pane READ pane WRITE setPane NOTIFY paneChanged)
    Q_PROPERTY(bool gamingMode READ gamingMode CONSTANT)
    /// A game library started this and has the game's folder, updates and shortcuts (Library in game.h).
    Q_PROPERTY(bool library READ library CONSTANT)
    /// The mods that take the game online in LinkSol's place, by name; empty without one.
    Q_PROPERTY(QString pluginOnline READ pluginOnline CONSTANT)
    Q_PROPERTY(bool prepared READ prepared NOTIFY changed)
    Q_PROPERTY(bool extracted READ extracted NOTIFY changed)
    Q_PROPERTY(bool playing READ playing NOTIFY changed)
    Q_PROPERTY(bool launching READ launching NOTIFY changed)
    Q_PROPERTY(QString statusLine READ statusLine NOTIFY changed)
    Q_PROPERTY(QString lastExit READ lastExit NOTIFY changed)
    Q_PROPERTY(QString saveNote READ saveNote NOTIFY changed)
    Q_PROPERTY(QString dataFolder READ dataFolder NOTIFY changed)
    Q_PROPERTY(QString spaceLine READ spaceLine NOTIFY changed)
    Q_PROPERTY(bool hideWhilePlaying READ hideWhilePlaying WRITE setHideWhilePlaying NOTIFY changed)
    Q_PROPERTY(bool discordPresence READ discordPresence WRITE setDiscordPresence NOTIFY changed)
    Q_PROPERTY(bool customLanguages READ customLanguages WRITE setCustomLanguages NOTIFY languageSettingsChanged)
    Q_PROPERTY(QVariantMap appearanceColors READ appearanceColors NOTIFY appearanceChanged)
    Q_PROPERTY(QString skin READ skin WRITE setSkin NOTIFY appearanceChanged)
    Q_PROPERTY(QString launcherLanguage READ launcherLanguage WRITE setLauncherLanguage NOTIFY languageSettingsChanged)
    Q_PROPERTY(QString language READ language NOTIFY languageChanged)
    Q_PROPERTY(QVariantList launcherLanguages READ launcherLanguages CONSTANT)
    Q_PROPERTY(QUrl logo READ logo NOTIFY changed)
    Q_PROPERTY(QString version READ version CONSTANT)
    Q_PROPERTY(QString gameName READ gameName NOTIFY changed)
    Q_PROPERTY(QString gameVersion READ gameVersion NOTIFY changed)
    Q_PROPERTY(int gameIndex READ gameIndex CONSTANT)
    Q_PROPERTY(bool raiders READ raiders CONSTANT)
    Q_PROPERTY(bool toolchainReady READ toolchainReady CONSTANT)
    Q_PROPERTY(QString toolchainStatus READ toolchainStatus CONSTANT)
    Q_PROPERTY(GameSettings* settings READ settings CONSTANT)
    Q_PROPERTY(Preparer* preparer READ preparer CONSTANT)
    Q_PROPERTY(GameSources* sources READ sources CONSTANT)
    Q_PROPERTY(OnlineModel* online READ online CONSTANT)
    Q_PROPERTY(ModsModel* mods READ mods CONSTANT)
    Q_PROPERTY(QString setupStep READ setupStep NOTIFY changed)
    Q_PROPERTY(QString recompileAsk READ recompileAsk NOTIFY changed)
    /// The last extraction stopped on files that fail the NCA's hash check: ask whether to continue with --allow-damaged.
    Q_PROPERTY(bool damagedAsk READ damagedAsk NOTIFY changed)
    /// Files the installed game was extracted with as read (extract/damaged-files.txt, written by an --allow-damaged run); 0 when clean.
    Q_PROPERTY(int damagedInstall READ damagedInstall NOTIFY changed)
    /// The installed build is not one LinkSol online play supports: what to tell the player; empty otherwise.
    Q_PROPERTY(QString unsupportedBuild READ unsupportedBuild NOTIFY changed)
    Q_PROPERTY(bool patchesNeedRecompile READ patchesNeedRecompile NOTIFY changed)
    Q_PROPERTY(bool scarletMigrationPrompt READ scarletMigrationPrompt NOTIFY scarletMigrationChanged)
    Q_PROPERTY(QString scarletMigrationSource READ scarletMigrationSource NOTIFY scarletMigrationChanged)
    Q_PROPERTY(QString scarletMigrationTarget READ scarletMigrationTarget NOTIFY scarletMigrationChanged)
    Q_PROPERTY(QString scarletMigrationSummary READ scarletMigrationSummary NOTIFY scarletMigrationChanged)
    Q_PROPERTY(QString scarletMigrationError READ scarletMigrationError NOTIFY scarletMigrationChanged)
public:
    explicit AppModel(QObject* parent = nullptr);
    QString pane() const { return pane_; }
    bool gamingMode() const;
    bool library() const { return Library::active(); }
    QString pluginOnline() const { return Library::plugins().join(", "); }
    /// How the last game ended, as an exit code; 0 when it was asked to.
    int exitCode() const { return exitCode_; }
    void setPane(const QString& pane);
    bool prepared() const { return cachedPrepared_; }
    bool extracted() const { return cachedExtracted_; }
    bool playing() const { return game_ != nullptr; }
    bool launching() const { return launching_; }
    QString statusLine() const;
    QString lastExit() const { return lastExit_.text(); }
    QString saveNote() const { return saveNote_.text(); }
    QString dataFolder() const { return cachedDataFolder_; }
    QString launchDataFolder() const { return cachedWorkDir_; }
    QString spaceLine() const { return cachedSpaceLine_; }
    bool hideWhilePlaying() const { return hide_; }
    void setHideWhilePlaying(bool on);
    bool discordPresence() const { return discord_; }
    void setDiscordPresence(bool on);
    bool customLanguages() const { return customLanguages_; }
    void setCustomLanguages(bool on);
    QVariantMap appearanceColors() const { return appearanceColors_; }
    QString skin() const { return skin_; }
    void setSkin(const QString& skin);
    Q_INVOKABLE void setAppearanceColor(const QString& name, QColor color);
    Q_INVOKABLE void resetAppearance();
    QString launcherLanguage() const { return launcherLanguage_; }
    void setLauncherLanguage(const QString& code);
    void notifyLanguageChanged();
    QString language() const { return language_; }
    static QVariantList launcherLanguages();
    static QString catalogFor(const QString& iniLanguage);
    qint64 gamePid() const { return game_ ? game_->processId() : 0; }
    QDateTime gameStarted() const { return started_; }
    bool gameOnline() const { return gameOnline_; }
    QString presenceFile() const;
    QUrl logo() const { return cachedLogo_; }
    int gameIndex() const { return 0; }
    bool raiders() const { return false; }
    bool toolchainReady() const { return cachedToolchainReady_; }
    QString toolchainStatus() const { return cachedToolchainStatus_.text(); }
    static QString version();
    QString gameName() const { return paths_.name(); }
    QString gameVersion() const { return paths_.version(); }
    GameSettings* settings() { return &settings_; }
    Preparer* preparer() { return &preparer_; }
    GameSources* sources() { return &sources_; }
    OnlineModel* online() { return &online_; }
    ModsModel* mods() { return &mods_; }
    QString setupStep() const { return setupStep_; }
    QString recompileAsk() const { return recompileAsk_; }
    bool damagedAsk() const { return damagedAsk_; }
    int damagedInstall() const { return cachedDamaged_; }
    QString unsupportedBuild() const { return cachedUnsupportedBuild_.text(); }
    /// `<extract>/damaged-files.txt`, prepare_pc_title.py's list of files written as read.
    QString damagedRecord() const;
    /// The game asks to close (Escape with the mouse free and its overlay closed): it writes this file, the launcher polls for it while the game runs.
    QString quitRequestFile() const;

    Q_INVOKABLE void play();
    /// Adds to the game's environment at launch (the in-game overlay's shm
    /// path). Set only by the windowed launcher; --launch-game has no overlay.
    void setGameEnvironmentHook(std::function<void(QProcessEnvironment&)> hook) { envHook_ = std::move(hook); }
    bool configureDirectLaunch(const QString& title, const QString& data);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void answerQuit(bool close);
    Q_INVOKABLE void prepare();
    Q_INVOKABLE void recompile();
    Q_INVOKABLE void askRecompile(bool full = false);
    Q_INVOKABLE void answerRecompile(bool yes);
    Q_INVOKABLE void answerDamaged(bool continueAnyway);
    Q_INVOKABLE void showDamagedAsk();
    /// Test only (INKYPAINT_DAMAGED_SAMPLE=ask|install): a stopped extraction (ask) or an install marked damaged, with sample files.
    void useDamagedSample(bool ask);
    /// Test only (INKYPAINT_QUIT_SAMPLE): the game's close request, without a game.
    void sampleQuitRequest() { emit quitRequested(); }
    Q_INVOKABLE void requestPrepare();
    Q_INVOKABLE void prepareOffline();
    Q_INVOKABLE void cancelSetup();
    Q_INVOKABLE void prepareWithPatches();
    Q_INVOKABLE void useDataFolder(const QString& folder);
    Q_INVOKABLE void autoFindLocalGame();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void refreshOnFocus();
    Q_INVOKABLE void revealGameFolder() { revealInFileManager(cachedWorkDir_.isEmpty() ? paths_.workDir() : cachedWorkDir_); }
    Q_INVOKABLE void revealGameLog();
    Q_INVOKABLE void revealSaveLocation();
    Q_INVOKABLE void uploadSupportLogs();
    Q_INVOKABLE void updatePatches() { online_.patches()->update(paths_); }
    Q_INVOKABLE bool patchesNeedRecompile() const { return cachedPatchesNeedRecompile_; }
    bool scarletMigrationPrompt() const { return scarletMigrationPrompt_; }
    QString scarletMigrationSource() const { return displayPath(scarletCandidate_.sourceRoot); }
    QString scarletMigrationTarget() const { return displayPath(scarletCandidate_.targetDataDir); }
    QString scarletMigrationSummary() const { return scarletCandidate_.summary(); }
    QString scarletMigrationError() const { return scarletMigrationError_; }
    Q_INVOKABLE void acceptScarletMigration();
    Q_INVOKABLE void dismissScarletMigration();

signals:
    void paneChanged();
    void changed();
    void scarletMigrationChanged();
    void minimizeRequested();
    void restoreRequested();
    void quitRequested();
    void directLaunchFinished(int status);
    /// The game process ended or failed to start.
    void gameEnded();
    void languageChanged();
    void languageSettingsChanged();
    void appearanceChanged();

private:
    bool refreshCachedState(bool includeSpace = false);
    void launchGameProcess(const QByteArray& grid0StdinPayload, bool onlineRun, const QString& deliveryNote = {});
    void ended(int status, QProcess::ExitStatus how);
    void setSetupStep(const QString& step);
    void startPrepare();
    void pollQuitRequest();
    void updateLanguage();

    QString pane_ = "play";
    QString setupStep_ = "idle";
    QString recompileAsk_;
    bool damagedAsk_ = false;
    int cachedDamaged_ = 0;
    UiMessage cachedUnsupportedBuild_;
    QString cachedBuildId_;
    bool sampleDamaged_ = false;
    QTimer* quitPoll_ = nullptr;
    bool setupOnline_ = false;
    QMetaObject::Connection patchesWait_;
    GamePaths paths_;
    QString cachedWorkDir_;
    QString cachedDataFolder_;
    QString cachedSpaceLine_;
    UiMessage cachedToolchainStatus_;
    QUrl cachedLogo_;
    QDateTime cachedLastPlayed_;
    bool cachedPrepared_ = false;
    bool cachedExtracted_ = false;
    bool cachedToolchainReady_ = false;
    bool cachedPatchesNeedRecompile_ = false;
    QElapsedTimer lastRefresh_;
    GameSettings settings_;
    Preparer preparer_;
    GameSources sources_;
    OnlineModel online_;
    ModsModel mods_;
    QProcess* game_ = nullptr;
    std::function<void(QProcessEnvironment&)> envHook_;
    QDateTime started_;
    QString launchLog_;
    UiMessage lastExit_, saveNote_;
    bool hide_ = true;
    bool direct_ = false;
    bool discord_ = true;
    bool customLanguages_ = false;
    QVariantMap appearanceColors_;
    QString skin_ = QStringLiteral("ink");
    QString launcherLanguage_ = QStringLiteral("en");
    QString language_ = QStringLiteral("en");
    bool gameOnline_ = false;
    bool launching_ = false;
    bool stopping_ = false;
    int exitCode_ = 0;
    ScarletMigrationCandidate scarletCandidate_;
    bool scarletMigrationPrompt_ = false;
    QString scarletMigrationError_;
};
