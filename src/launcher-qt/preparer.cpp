// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "preparer.h"
#include <QDir>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QThread>
#include <QUrl>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <unistd.h>
#endif

static QString localPath(const QString& file) {
    QUrl u(file);
    return u.isLocalFile() ? u.toLocalFile() : file;
}

void GameSources::take(const QString& file) {
    QString path = localPath(file);
    QFileInfo f(path);
    QString name = f.fileName().toLower();
    if (f.isDir()) {
        scan(path);
        return;
    }
    if (name == "prod.keys") prodKeys_ = path;
    else if (name == "title.keys") titleKeys_ = path;
    else if (f.suffix().toLower() == "nsp") {
        if (name.contains(Game::updateID.toLower()) || name.contains("[upd]")) update_ = path;
        else if (name.contains(Game::titleID.toLower()) || name.contains("[base]")) base_ = path;
    } else return;
    emit changed();
}

void GameSources::scan(const QString& folder) {
    QDir dir(localPath(folder));
    for (const QFileInfo& f : dir.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (f.isDir()) {
            for (const QFileInfo& g : QDir(f.filePath()).entryInfoList(QDir::Files)) take(g.filePath());
        } else {
            take(f.filePath());
        }
    }
}

void GameSources::setSlot(const QString& slot, const QString& file) {
    QString path = localPath(file);
    if (slot == "base") base_ = path;
    else if (slot == "update") update_ = path;
    else if (slot == "prodKeys") prodKeys_ = path;
    else if (slot == "titleKeys") titleKeys_ = path;
    emit changed();
}

Preparer::Preparer(QObject* parent) : QObject(parent) {}

QString Preparer::started() const { return started_.isValid() ? started_.toString("HH:mm") : QString(); }

int Preparer::jobs() {
    qint64 gb = 0;
#ifdef Q_OS_WIN
    MEMORYSTATUSEX m;
    m.dwLength = sizeof m;
    if (GlobalMemoryStatusEx(&m)) gb = qint64(m.ullTotalPhys >> 30);
#else
    long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && size > 0) gb = (qint64(pages) * size) >> 30;
#endif
    /* the recompiler holds its compiles to a memory budget (half of the memory less 1 GB), so the threads only
       bound how many small compiles run at once: four on 8 GB, else one for each 768 MB past 2 GB, up to every
       thread of the CPU (snx_build_threads, which --jobs 0 would ask for) */
    const qint64 threads = qMax(2, QThread::idealThreadCount());
    if (gb <= 8) return int(qMin<qint64>(4, threads));
    return int(qBound<qint64>(2, (gb - 2) * 1024 / 768, threads));
}

void Preparer::setOptimization(int level) { optimization_ = qBound(0, level, 3); }
void Preparer::setProfileTiers(bool on) { profileTiers_ = on; }
void Preparer::setBranchProfiles(bool on) { branchProfiles_ = on; }

void Preparer::start(const GameSources* sources, const GamePaths& paths, bool recompileOnly) {
    if (running()) return;
    if (!Bundled::isComplete()) {
        const QString path = Bundled::runtime();
        if (QFileInfo(path).isFile())
            fail(tr("The runtime isn't executable: %1\nCheck its file permissions.").arg(path));
        else
            fail(tr("The runtime (scarletnx) was not found at: %1\nFor a source build, build scarletnx and set INKYPAINT_RUNTIME to its full path. For a downloaded package, reinstall the complete package.").arg(path));
        return;
    }
    cancelled_ = false;
    dlc_ = false;
    log_.clear();
    emit logChanged();
    started_ = QDateTime::currentDateTime();
    extract_ = compile_ = 0;
    functionProgress_ = false;
    paths_ = paths;
    QDir().mkpath(paths.data);
    extractArgs_.clear();
    if (recompileOnly && !paths_.isExtracted() && paths.isPrepared()) {
        paths_.sourceFolder = QDir(paths.gameDir()).filePath(paths.titleID + "_data");
    }
    if (paths_.isExtracted()) {
        append("Already extracted: " + displayPath(paths_.work()));
        extract_ = 1;
    } else {
        if (recompileOnly) {
            fail(tr("The extracted game is missing. Set up the game again from the Files page."));
            return;
        }
        if (paths.raiders()) {
            if (paths.sourcePackage.isEmpty()) {
                fail(tr("Choose a decrypted Raiders folder or NUP file. No keys are needed."));
                return;
            }
            extractArgs_ = {"--data", paths.data, "-x", paths.sourcePackage, "--out", paths.work()};
        } else if (!sources->complete()) {
            fail(tr("Choose the game, its update and your prod.keys first."));
            return;
        } else {
            extractArgs_ = {"--data", paths.data, "-x", sources->base_, "--update", sources->update_, "--keys",
                        sources->prodKeys_};
            if (!sources->titleKeys_.isEmpty()) extractArgs_ << "--title-keys" << sources->titleKeys_;
            extractArgs_ << "--out" << paths.work();
        }
    }
    phase_ = extractArgs_.isEmpty() ? "recompiling" : "extracting";
    emit changed();
    step();
}

/// The next command: the extraction (unless it is there), then the recompile
void Preparer::step() {
    if (phase_ == "extracting") {
        detail_ = tr("Reading the game");
        run(extractArgs_);
    } else {
        detail_ = tr("Translating the game for this PC");
        QString outdir = paths_.recompiled();
        const QFileInfo installed(paths_.gameDir());
        if (installed.isSymLink()) { // also a game whose old code a stopped recompile deleted: it is made there again
            const QFileInfo target(installed.canonicalFilePath());
            if (target.isDir() && target.fileName() == paths_.titleID)
                outdir = target.absolutePath();
        }
        /* -O <optimization_>: LLVM's level for the game's code, which the player picks on the Files page. The runtime's
           own JIT keeps its level from the game's ini (optimization_level, 2 by default), which only an AOT pack needs
           to match. A game that is made already keeps its code until it is prepared again: the level is part of what
           the module records */
        QStringList args = {"--data", paths_.data, "-r", paths_.work(), "--outdir", outdir, "--runtime", Bundled::runtime(),
                            "--jobs", QString::number(jobs()), "-O", QString::number(optimization_)};
        /* the profile-guided tiers and the branch weights: a measured profile's, when one matches this build */
        if (profileTiers_) args << "--aot_profile_tiers=1";
        if (!branchProfiles_) args << "--ir_branch_profile=off";
        run(args);
    }
    emit changed();
}

void Preparer::installDlc(const QString& file, const GameSources* sources, const GamePaths& paths) {
    if (running()) return;
    dlc_ = true;
    extractArgs_.clear();
    if (!paths.isPrepared() || !Bundled::isComplete()) {
        fail(tr("Prepare the base game and install the runtime first."));
        return;
    }
    paths_ = paths;
    extractArgs_ = {"--data", paths.data, "--install-dlc", localPath(file), "--outdir", paths.recompiled()};
    if (!sources->prodKeys_.isEmpty()) extractArgs_ << "--keys" << sources->prodKeys_;
    if (!sources->titleKeys_.isEmpty()) extractArgs_ << "--title-keys" << sources->titleKeys_;
    retryDlc();
}

void Preparer::installDlcs(const QStringList& files, const GameSources* sources, const GamePaths& paths) {
    if (running() || files.isEmpty()) return;
    QStringList rest = files;
    QString first = rest.takeFirst();
    installDlc(first, sources, paths);
    if (dlc_ && !extractArgs_.isEmpty()) dlcQueue_ = rest; // not when the first could not start
}

void Preparer::retryDlc() {
    if (running() || !dlc_ || extractArgs_.isEmpty()) return;
    cancelled_ = false;
    log_.clear();
    emit logChanged();
    started_ = QDateTime::currentDateTime();
    extract_ = compile_ = 0;
    functionProgress_ = false;
    phase_ = "installingDlc";
    detail_ = tr("Installing optional DLC; the base game is kept");
    emit changed();
    run(extractArgs_);
}

void Preparer::run(const QStringList& args) {
    process_ = new QProcess(this);
    process_->setProgram(Bundled::runtime());
    process_->setArguments(args);
    auto environment = Bundled::environment();
    environment.insert(QStringLiteral("INKYPAINT_EXPECT_TITLE"), paths_.titleID);
    process_->setProcessEnvironment(environment);
    process_->setProcessChannelMode(QProcess::MergedChannels);
    append("> scarletnx " + args.join(' '));
    connect(process_, &QProcess::readyReadStandardOutput, this, [this] { consume(process_->readAllStandardOutput()); });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) fail(tr("The runtime couldn't start: %1").arg(process_->errorString()));
    });
    connect(process_, &QProcess::finished, this, [this](int status, QProcess::ExitStatus how) {
        consume(process_->readAllStandardOutput());
        if (!partial_.trimmed().isEmpty()) parse(partial_);
        partial_.clear();
        process_->deleteLater();
        process_ = nullptr;
        if (cancelled_) {
            fail(tr("Stopped. Preparing again picks up where it stopped."));
            return;
        }
        if (status != 0 || how != QProcess::NormalExit) {
            QString last;
            for (int i = log_.size() - 1; i >= 0 && last.isEmpty(); i--)
                if (log_[i].contains("error", Qt::CaseInsensitive) || log_[i].contains("cannot", Qt::CaseInsensitive))
                    last = log_[i];
            fail(last.isEmpty() ? tr("The runtime stopped with status %1.").arg(status) : last);
            return;
        }
        if (dlc_ && !dlcQueue_.isEmpty()) {
            int at = extractArgs_.indexOf("--install-dlc");
            if (at >= 0 && at + 1 < extractArgs_.size()) {
                extractArgs_[at + 1] = localPath(dlcQueue_.takeFirst());
                detail_ = tr("Installing optional DLC; %1 more after this one").arg(dlcQueue_.size());
                emit changed();
                run(extractArgs_);
                return;
            }
        }
        if (phase_ == "extracting") {
            extract_ = 1;
            phase_ = "recompiling";
            step();
            return;
        }
        compile_ = 1;
        if (paths_.isPrepared()) {
            phase_ = "done";
            detail_ = tr("Done");
            emit changed();
            emit finished();
        } else {
            fail(tr("The recompile ended without making the game. See the details."));
        }
    });
    process_->start();
}

void Preparer::cancel() {
    cancelled_ = true;
    if (process_) process_->kill();
}

void Preparer::reset() {
    if (running()) return;
    phase_ = "idle";
    dlc_ = false;
    failure_.clear();
    emit changed();
}

void Preparer::fail(const QString& why) {
    dlcQueue_.clear();
    phase_ = "failed";
    failure_ = why;
    emit changed();
    emit finished();
}

/// The runtime's output in rows: "\r" ends the extraction's progress rows, which rewrite one line in a terminal
void Preparer::consume(const QByteArray& bytes) {
    partial_ += QString::fromUtf8(bytes);
    QStringList rows = partial_.split(QRegularExpression("[\r\n]"));
    partial_ = rows.takeLast();
    for (const QString& row : rows)
        if (!row.trimmed().isEmpty()) parse(row);
}

static QList<qint64> numbers(const QString& s) {
    QList<qint64> out;
    QRegularExpressionMatchIterator it = QRegularExpression("\\d+").globalMatch(s);
    while (it.hasNext()) out.append(it.next().captured().toLongLong());
    return out;
}

void Preparer::parse(const QString& row) {
    QString t = row.trimmed();
    QList<qint64> n = numbers(t);
    if (t.startsWith("extracted ") && n.size() >= 2 && n[1] > 0) { // "extracted 1229 of 3164 MB (38%)"
        extract_ = qMin(1.0, double(n[0]) / double(n[1]));
        detail_ = tr("Extracted %1 of %2 MB").arg(n[0]).arg(n[1]);
        emit changed();
        if (!log_.isEmpty() && log_.last().trimmed().startsWith("extracted ")) {
            log_.last() = row;
            emit logChanged();
            return;
        }
    } else if (t.startsWith("completed functions ") && n.size() >= 2 && n[1] > 0) {
        functionProgress_ = true;
        compile_ = qMin(1.0, double(n[0]) / double(n[1]));
        detail_ = (compile_ == 1.0 ? tr("Completed %1 of %2 functions. Finishing the recompile.")
                                   : tr("Completed %1 of %2 functions")).arg(n[0]).arg(n[1]);

        emit changed();
    } else if (!functionProgress_ && t.startsWith("compiled block ") && n.size() >= 2 && n[1] > 0) { // "compiled block 37/246: code_36"
        compile_ = qMin(1.0, double(n[0]) / double(n[1]));
        detail_ = compile_ == 1.0 ? tr("Finishing the recompile")
                                  : tr("Compiled %1 of %2 blocks").arg(n[0]).arg(n[1]);
        emit changed();
    } else if (t.startsWith("Built ")) {
        detail_ = tr("Verifying the output");

        emit changed();
    }
    append(row);
}

void Preparer::append(const QString& row) {
    log_.append(row);
    if (log_.size() > 400) log_.erase(log_.begin(), log_.begin() + (log_.size() - 400));
    emit logChanged();
}
