// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
// The update check: asks the project's Forgejo for the latest release when the launcher starts, offers a newer one in a
// banner, and (where the install can be swapped) downloads it, checks its SHA-256 and swaps it in after the launcher quits
#pragma once
#include "uimessage.h"
#include <QByteArray>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QVariantList>

namespace UpdateLogic {
struct Asset {
    QString name, url;
};
struct Release {
    QString tag, page, notes;
    QList<Asset> assets;
    bool valid() const { return !tag.isEmpty(); }
};
/// true when tag is a newer version than current ("v0.2.1" over "0.2.0"; a pre-release is older than its release)
bool newer(const QString& tag, const QString& current);
/// A Forgejo release (its API's JSON); draft and pre-release ones give an invalid Release
Release parseRelease(const QByteArray& json);
/// The name's ending for this system's package ("windows-x86_64.zip"), or empty where there is none to swap in
QString packageEnding();
/// The asset of this system's package, and the checksum file's, in a release
Asset packageAsset(const Release& release, const QString& ending);
Asset checksumAsset(const Release& release);
/// The hash of file name in a SHA256SUMS text, lower case, or empty
QString checksumOf(const QByteArray& sums, const QString& name);
/// The script that swaps the new install in after process pid ended and starts it again (shell or batch by system)
QString swapScript(bool windows, qint64 pid, const QString& installDir, const QString& stagedDir, const QString& exeName);
/// The variables ("NAME=value") that give the Windows script its paths: cmd reads the environment in UTF-16
QStringList swapEnvironment(const QString& installDir, const QString& stagedDir, const QString& exeName);
/// Why the last swap stopped, from its swap.log, or empty when it finished (or there is no log)
QString swapFailure(const QString& log);
} // namespace UpdateLogic

class Updater : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList releaseHistory READ releaseHistory NOTIFY historyChanged)
    Q_PROPERTY(QString historyStatus READ historyStatus NOTIFY historyChanged)
    Q_PROPERTY(QVariantList releaseCommits MEMBER releaseCommits_ NOTIFY detailsChanged)
    Q_PROPERTY(QString releaseNote READ releaseNote NOTIFY detailsChanged)
    Q_PROPERTY(QString commitStatus READ commitStatus NOTIFY detailsChanged)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed)
    Q_PROPERTY(QString state READ state NOTIFY changed) // idle, available, downloading, ready, failed
    Q_PROPERTY(QString version READ version NOTIFY changed)
    Q_PROPERTY(QString notes READ notes NOTIFY changed)
    Q_PROPERTY(double progress READ progress NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(bool canApply READ canApply NOTIFY changed)
    Q_PROPERTY(bool justUpdated READ justUpdated NOTIFY changed)       // the first start after an update the launcher made
    Q_PROPERTY(QString updatedVersion READ updatedVersion NOTIFY changed)
    Q_PROPERTY(QString updatedNotes READ updatedNotes NOTIFY changed) // that release's notes: its commits and their messages
public:
    explicit Updater(const QString& currentVersion, QObject* parent = nullptr);
    QVariantList releaseHistory() const { return history_; }
    QString historyStatus() const { return historyStatus_.text(); }
    QString releaseNote() const { return releaseNote_.text(); }
    QString commitStatus() const { return commitStatus_.text(); }
    void notifyLanguageChanged() { emit changed(); emit historyChanged(); emit detailsChanged(); }
    Q_INVOKABLE void loadHistory();
    Q_INVOKABLE void loadReleaseDetails(const QString& tag);
    bool enabled() const { return enabled_; }
    void setEnabled(bool on);
    QString state() const { return state_; }
    QString version() const { return release_.tag; }
    QString notes() const { return release_.notes; }
    double progress() const { return progress_; }
    bool justUpdated() const { return !updatedVersion_.isEmpty(); }
    QString updatedVersion() const { return updatedVersion_; }
    QString updatedNotes() const { return updatedNotes_; }
    QString error() const { return error_.text(); }
    /// the install can be replaced here: a folder that this account can rename, and a package for this system
    bool canApply() const;
    /// Asks Forgejo about the latest release (silent when the network fails; not at all when the check is off)
    Q_INVOKABLE void check();
    /// Downloads, checks and unpacks the update, then swaps it in and restarts; opens the release page where it can't
    Q_INVOKABLE void install();
    Q_INVOKABLE void openPage() const;
    Q_INVOKABLE void dismiss();
    Q_INVOKABLE void closeUpdated(); // the notes of the update were read: they do not show again
signals:
    void changed();
    void historyChanged();
    void detailsChanged();
private:
    void loadHistoryPage(int page);
    QVariantList history_, releaseCommits_;
    UiMessage releaseNote_, commitStatus_, historyStatus_;
    int detailsRequest_ = 0;
    void loadCommits(const QString& tag, const QString& previous, int requestId);
    bool historyLoading_ = false;
    void fail(const UiMessage& why);
    void download(const UpdateLogic::Asset& asset, const QString& expected);
    void unpack(const QString& archive);
    void swapAndQuit(const QString& stagedDir);
    QString workDir() const;
    QNetworkAccessManager net_;
    QString current_, state_ = "idle", updatedVersion_, updatedNotes_;
    UiMessage error_;
    UpdateLogic::Release release_;
    UpdateLogic::Asset sums_;
    double progress_ = 0;
    bool enabled_ = true;
};
