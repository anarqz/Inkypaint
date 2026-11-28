// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "game.h"
#include "gamesettings.h"
#include "onlinemodel.h"
#include "preparer.h"
#include <QDateTime>
#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QUrl>

class AppModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString pane READ pane WRITE setPane NOTIFY paneChanged)
    Q_PROPERTY(bool gamingMode READ gamingMode CONSTANT)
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
    Q_PROPERTY(QString setupStep READ setupStep NOTIFY changed)
    Q_PROPERTY(QString recompileAsk READ recompileAsk NOTIFY changed)
    Q_PROPERTY(bool patchesNeedRecompile READ patchesNeedRecompile NOTIFY changed)
public:
    explicit AppModel(QObject* parent = nullptr);
    QString pane() const { return pane_; }
    bool gamingMode() const;
    void setPane(const QString& pane);
    bool prepared() const { return cachedPrepared_; }
    bool extracted() const { return cachedExtracted_; }
    bool playing() const { return game_ != nullptr; }
    bool launching() const { return launching_; }
    QString statusLine() const;
    QString lastExit() const { return lastExit_; }
    QString saveNote() const { return saveNote_; }
    QString dataFolder() const { return cachedDataFolder_; }
    QString launchDataFolder() const { return cachedWorkDir_; }
    QString spaceLine() const { return cachedSpaceLine_; }
    bool hideWhilePlaying() const { return hide_; }
    void setHideWhilePlaying(bool on);
    bool discordPresence() const { return discord_; }
    void setDiscordPresence(bool on);
    qint64 gamePid() const { return game_ ? game_->processId() : 0; }
    QDateTime gameStarted() const { return started_; }
    bool gameOnline() const { return gameOnline_; }
    QString presenceFile() const;
    QUrl logo() const { return cachedLogo_; }
    int gameIndex() const { return 0; }
    bool raiders() const { return false; }
    bool toolchainReady() const { return cachedToolchainReady_; }
    QString toolchainStatus() const { return cachedToolchainStatus_; }
    static QString version();
    QString gameName() const { return paths_.name(); }
    QString gameVersion() const { return paths_.version(); }
    GameSettings* settings() { return &settings_; }
    Preparer* preparer() { return &preparer_; }
    GameSources* sources() { return &sources_; }
    OnlineModel* online() { return &online_; }
    QString setupStep() const { return setupStep_; }
    QString recompileAsk() const { return recompileAsk_; }

    Q_INVOKABLE void play();
    bool configureDirectLaunch(const QString& title, const QString& data);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void answerQuit(bool close);
    Q_INVOKABLE void prepare();
    Q_INVOKABLE void recompile();
    Q_INVOKABLE void askRecompile(bool full = false);
    Q_INVOKABLE void answerRecompile(bool yes);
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

signals:
    void paneChanged();
    void changed();
    void minimizeRequested();
    void restoreRequested();
    void quitRequested();
    void directLaunchFinished(int status);

private:
    bool refreshCachedState(bool includeSpace = false);
    void launchGameProcess(const QByteArray& grid0StdinPayload, bool onlineRun, const QString& deliveryNote = {});
    void ended(int status, QProcess::ExitStatus how);
    void setSetupStep(const QString& step);
    void startPrepare();

    QString pane_ = "play";
    QString setupStep_ = "idle";
    QString recompileAsk_;
    bool setupOnline_ = false;
    QMetaObject::Connection patchesWait_;
    GamePaths paths_;
    QString cachedWorkDir_;
    QString cachedDataFolder_;
    QString cachedSpaceLine_;
    QString cachedToolchainStatus_;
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
    QProcess* game_ = nullptr;
    QDateTime started_;
    QString launchLog_;
    QString lastExit_;
    QString saveNote_;
    bool hide_ = true;
    bool direct_ = false;
    bool discord_ = true;
    bool gameOnline_ = false;
    bool launching_ = false;
    bool stopping_ = false;
};
