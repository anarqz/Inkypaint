// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "game.h"
#include "uimessage.h"
#include <QDateTime>
#include <QObject>
#include <QProcess>
#include <QStringList>

class GameSources : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString base MEMBER base_ NOTIFY changed)
    Q_PROPERTY(QString update MEMBER update_ NOTIFY changed)
    Q_PROPERTY(QStringList dlcs MEMBER dlcs_ NOTIFY changed)
    Q_PROPERTY(QString dlcSummary READ dlcSummary NOTIFY changed)
    Q_PROPERTY(QString prodKeys MEMBER prodKeys_ NOTIFY changed)
    Q_PROPERTY(QString titleKeys MEMBER titleKeys_ NOTIFY changed)
    Q_PROPERTY(bool complete READ complete NOTIFY changed)
public:
    using QObject::QObject;
    QString base_, update_, prodKeys_, titleKeys_;
    QStringList dlcs_;
    bool complete() const { return !base_.isEmpty() && !update_.isEmpty() && !prodKeys_.isEmpty(); }
    QString dlcSummary() const;
    Q_INVOKABLE void scan(const QString& folder);
    Q_INVOKABLE void take(const QString& file);
    Q_INVOKABLE void setSlot(const QString& slot, const QString& file);
    Q_INVOKABLE void addDlc(const QString& file);
    Q_INVOKABLE void clearDlcs();
signals:
    void changed();
};

/// Runs the bundled scripts/prepare_pc_title.py pipeline using the bundled portable toolchain
/// (Python, clang++, cmake, ninja, nx_extract, dmsh_xlate) so end users never install MSYS2 or .NET.
class Preparer : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString failure READ failure NOTIFY changed)
    Q_PROPERTY(double fraction READ fraction NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QStringList log READ log NOTIFY logChanged)
    Q_PROPERTY(bool running READ running NOTIFY changed)
    Q_PROPERTY(QString started READ started NOTIFY changed)
    /// Files of the game package that failed the NCA's hash check, when the last
    /// extraction stopped on them (the script's "damaged" event); empty otherwise.
    Q_PROPERTY(int damagedCount READ damagedCount NOTIFY changed)
    Q_PROPERTY(QStringList damagedFiles READ damagedFiles NOTIFY changed)
public:
    explicit Preparer(QObject* parent = nullptr);
    QString phase() const { return phase_; }
    QString failure() const { return failure_.text(); }
    double fraction() const { return fraction_; }
    QString detail() const { return detail_.text(); }
    void notifyLanguageChanged() { emit changed(); }
    QStringList log() const { return log_; }
    bool running() const { return phase_ == "extracting" || phase_ == "recompiling"; }
    QString started() const;
    static int jobs();
    int damagedCount() const { return damagedCount_; }
    QStringList damagedFiles() const { return damagedFiles_; }
    /// Test only: a stopped extraction with sample damaged files (INKYPAINT_DAMAGED_SAMPLE).
    void useDamagedSample();

    void start(const GameSources* sources, const GamePaths& paths, bool recompileOnly = false, bool applyGrid0Mods = false, const QString& modsOff = {},
               bool allowDamaged = false);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void reset();

signals:
    void changed();
    void logChanged();
    void finished();

private:
    void consume(const QByteArray& bytes);
    void parse(const QString& row);
    void append(const QString& row, bool emitSignal = true);
    void fail(const UiMessage& why);

    QString phase_ = "idle";
    UiMessage failure_, detail_;
    double fraction_ = 0.0;
    QStringList log_;
    bool logDirty_ = false;
    QDateTime started_;
    QProcess* process_ = nullptr;
    QString partial_;
    bool cancelled_ = false;
    int damagedCount_ = 0;
    QStringList damagedFiles_;
    GamePaths paths_;
};
