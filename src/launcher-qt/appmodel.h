// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "game.h"
#include "gamesettings.h"
#include "modsmodel.h"
#include "onlinemodel.h"
#include "preparer.h"
#include <QDateTime>
#include <QFile>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <QUrl>
#include <QVariantList>

/// The launcher's state: where the game is, whether it is ready, and the game while it runs (the Mac's AppModel)
class AppModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString pane READ pane WRITE setPane NOTIFY paneChanged) // play, online, settings, files
    Q_PROPERTY(bool gamingMode READ gamingMode CONSTANT)
    Q_PROPERTY(QString recompileReason READ recompileReason NOTIFY changed)
    Q_PROPERTY(bool prepared READ prepared NOTIFY changed)
    Q_PROPERTY(bool extracted READ extracted NOTIFY changed)
    Q_PROPERTY(bool playing READ playing NOTIFY changed)
    Q_PROPERTY(QString statusLine READ statusLine NOTIFY changed)
    Q_PROPERTY(QString lastExit READ lastExit NOTIFY changed)
    Q_PROPERTY(QString saveNote READ saveNote NOTIFY changed)
    Q_PROPERTY(QString dataFolder READ dataFolder NOTIFY changed)
    Q_PROPERTY(QString spaceLine READ spaceLine NOTIFY changed)
    Q_PROPERTY(bool hideWhilePlaying READ hideWhilePlaying WRITE setHideWhilePlaying NOTIFY changed)
    Q_PROPERTY(bool discordPresence READ discordPresence WRITE setDiscordPresence NOTIFY changed)
    // The launcher's language (dist/launcher/i18n): the game ini's language, or its own when custom_languages is on
    Q_PROPERTY(bool customLanguages READ customLanguages WRITE setCustomLanguages NOTIFY languageSettingsChanged)
    Q_PROPERTY(QString launcherLanguage READ launcherLanguage WRITE setLauncherLanguage NOTIFY languageSettingsChanged)
    Q_PROPERTY(QString language READ language NOTIFY languageChanged) // the catalog code in effect, "en" for none
    Q_PROPERTY(QVariantList launcherLanguages READ launcherLanguages CONSTANT) // the picker's: value code, label name
    Q_PROPERTY(QUrl logo READ logo NOTIFY changed)
    Q_PROPERTY(QString version READ version CONSTANT) // inkypaint's, as v0.2.0 is shown
    Q_PROPERTY(QString gameName READ gameName NOTIFY changed)
    Q_PROPERTY(QString gameVersion READ gameVersion NOTIFY changed)
    Q_PROPERTY(int gameIndex READ gameIndex WRITE setGameIndex NOTIFY changed)
    Q_PROPERTY(bool raiders READ raiders NOTIFY changed)
    Q_PROPERTY(QVariantList games READ games NOTIFY changed)  // every game the launcher knows: index, name, version, installed, selected
    Q_PROPERTY(int installedCount READ installedCount NOTIFY changed) // how many are set up
    Q_PROPERTY(QString sourceFolder READ sourceFolder NOTIFY changed)
    Q_PROPERTY(QString sourcePackage READ sourcePackage NOTIFY changed)
    Q_PROPERTY(GameSettings* settings READ settings CONSTANT)
    Q_PROPERTY(Preparer* preparer READ preparer CONSTANT)
    Q_PROPERTY(GameSources* sources READ sources CONSTANT)
    Q_PROPERTY(OnlineModel* online READ online CONSTANT)
    Q_PROPERTY(ModsModel* mods READ mods CONSTANT)
    Q_PROPERTY(QString setupStep READ setupStep NOTIFY changed) // idle, askingOnline, downloadingPatches
    Q_PROPERTY(QString recompileAsk READ recompileAsk NOTIFY changed) // "", or the recompile waiting for a yes: code, full
    // the recompile's -O: 0 is its fastest level and the game's slowest, 3 the opposite (the Files page's slider)
    Q_PROPERTY(int recompileOptimization READ recompileOptimization WRITE setRecompileOptimization NOTIFY changed)
    // the ranked functions at O2 and the rest at O1, from a measured layout profile (the Files page's switch)
    Q_PROPERTY(bool recompileProfileTiers READ recompileProfileTiers WRITE setRecompileProfileTiers NOTIFY changed)
    // uses the measured branch profile that matches the game's build, unless it is off (the Files page's switch)
    Q_PROPERTY(bool recompileBranchProfiles READ recompileBranchProfiles WRITE setRecompileBranchProfiles NOTIFY changed)
public:
    explicit AppModel(QObject* parent = nullptr);
    QString pane() const { return pane_; }
    bool gamingMode() const;
    void setPane(const QString& pane);
    QString recompileReason() const;
    bool prepared() const { return paths_.isPrepared(); }
    bool extracted() const { return paths_.isExtracted(); }
    bool playing() const { return game_ != nullptr; }
    QString statusLine() const;
    QString lastExit() const { return lastExit_; }
    QString saveNote() const { return saveNote_; }
    QString dataFolder() const { return displayPath(paths_.data); }
    QString launchDataFolder() const { return paths_.data; }
    QString spaceLine() const;
    bool hideWhilePlaying() const { return hide_; }
    void setHideWhilePlaying(bool on);
    bool discordPresence() const { return discord_; }
    void setDiscordPresence(bool on);
    bool customLanguages() const { return customLanguages_; }
    void setCustomLanguages(bool on);
    QString launcherLanguage() const { return launcherLanguage_; }
    void setLauncherLanguage(const QString& code);
    QString language() const { return language_; }
    static QVariantList launcherLanguages();
    static QString catalogFor(const QString& iniLanguage); // the game ini's language value -> catalog code
    qint64 gamePid() const { return game_ ? game_->processId() : 0; }
    QDateTime gameStarted() const { return started_; }
    bool gameOnline() const { return gameOnline_; } // this run was started with the LinkSol sign-in
    // the runtime's status for the rich presence, beside its log (src/nx/runtime/inkypaint_presence.c)
    QString presenceFile() const;
    // made by the runtime when Escape is pressed in the game (src/nx/runtime/inkypaint_launcher.c), beside presenceFile()
    QString quitRequestFile() const;
    QUrl logo() const;
    int gameIndex() const { return paths_.raiders() ? 1 : 0; }
    void setGameIndex(int index);
    bool raiders() const { return paths_.raiders(); }
    QVariantList games() const;
    int installedCount() const;
    QString sourceFolder() const { return displayPath(paths_.sourceFolder); }
    QString sourcePackage() const { return paths_.sourcePackage; }
    Q_INVOKABLE bool useDecryptedFolder(const QString& folder);
    Q_INVOKABLE bool useNupFile(const QString& file);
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
    int recompileOptimization() const { return optimization_; }
    void setRecompileOptimization(int level);
    bool recompileProfileTiers() const { return profileTiers_; }
    void setRecompileProfileTiers(bool on);
    bool recompileBranchProfiles() const { return branchProfiles_; }
    void setRecompileBranchProfiles(bool on);

    Q_INVOKABLE void play();
    // Selects a shortcut's game without changing launcher preferences.
    bool configureDirectLaunch(const QString& title, const QString& data);
    Q_INVOKABLE void stop();
    // the answer to quitRequested: true closes the game, false lets it play on (hidden again when hide while playing)
    Q_INVOKABLE void answerQuit(bool close);
    Q_INVOKABLE void prepare();
    Q_INVOKABLE void installDlc(const QString& file);
    Q_INVOKABLE void installDlcs(const QStringList& files);
    Q_INVOKABLE void recompile(); // for the LinkSol patches: the extraction is kept, so it is the recompile alone
    // Every Recompile button asks first, and nothing changes until the answer is yes: the old code is deleted as the
    // recompile starts. full is the Files page's, which sets the game up again as requestPrepare does
    Q_INVOKABLE void askRecompile(bool full = false);
    Q_INVOKABLE void answerRecompile(bool yes);
    // Setting up asks about online play first: signed in, LinkSol's patches are downloaded before the recompile, so they
    // are compiled in the first time instead of needing a second recompile after signing in
    Q_INVOKABLE void requestPrepare(); // signed in: patches, then prepare. Otherwise asks (setupStep askingOnline)
    Q_INVOKABLE void prepareOffline(); // the question answered no: prepare without the patches
    Q_INVOKABLE void cancelSetup();
    Q_INVOKABLE void prepareWithPatches(); // signed in: the patches downloaded, then prepare
    Q_INVOKABLE void useDataFolder(const QString& folder); // a path or a file: URL
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void revealGameFolder() { revealInFileManager(paths_.gameDir()); }
    Q_INVOKABLE void uploadSupportLogs();
    Q_INVOKABLE void revealGameLog() { revealInFileManager(paths_.gameLog()); }
    // The folders that hold this game's saves, opened in the file manager; none yet, saveNote says where they will be
    Q_INVOKABLE void revealSaveLocation();
    Q_INVOKABLE void updatePatches() { online_.patches()->update(paths_); }
    Q_INVOKABLE bool patchesNeedRecompile() { return online_.patches()->needsRecompile(paths_); }

signals:
    void paneChanged();
    void changed();
    void minimizeRequested();
    void restoreRequested();
    void quitRequested(); // Escape in the game: ask whether to close it, then answerQuit
    void directLaunchFinished(int status);
    void languageChanged();         // the effective code changed: load its catalog and retranslate
    void languageSettingsChanged(); // custom_languages or launcher_language

private:
    void ended(int status, QProcess::ExitStatus how);
    bool deployRuntime(QString* error);
    void pollQuitRequest();
    void setSetupStep(const QString& step);
    void startPrepare(); // prepare, from the start again if the last one ended
    void updateLanguage();
    QString pane_ = "play";
    QString setupStep_ = "idle";
    QString recompileAsk_;
    bool setupOnline_ = false; // this setup chose online: play online once it is done
    QMetaObject::Connection patchesWait_;
    GamePaths paths_;
    GameSettings settings_;
    Preparer preparer_;
    GameSources sources_;
    OnlineModel online_;
    ModsModel mods_{&paths_, &settings_};
    QProcess* game_ = nullptr;
    QFile* gameOutput_ = nullptr;
    QDateTime started_;
    QString launchLog_;
    QString lastExit_;
    QString saveNote_;
    bool hide_ = true;
    bool direct_ = false;
    bool discord_ = true;
    bool customLanguages_ = false;
    QString launcherLanguage_ = QStringLiteral("en");
    QString language_ = QStringLiteral("en");

    bool gameOnline_ = false; // the running game got the LinkSol password: it plays online
    int optimization_ = 3;    // the recompile's level for the game's code, kept for the next recompile
    bool profileTiers_ = false;   // the recompile's --aot_profile_tiers
    bool branchProfiles_ = true;  // the recompile's branch weights, from the profile that matches the build
    bool stopping_ = false; // Quit was asked for: its end is no surprise
    bool askingQuit_ = false; // quitRequested is waiting for answerQuit: a second request does not ask again
    QTimer* quitPoll_ = nullptr;
};
