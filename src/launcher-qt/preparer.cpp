// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "preparer.h"
#include "grid0patches.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>
#include <QThread>
#include <QUrl>
#ifdef Q_OS_WIN
#include <windows.h>
#elif defined(Q_OS_LINUX)
#include <QFile>
#endif

static QString localPath(const QString& file) {
    QUrl u(file);
    return u.isLocalFile() ? u.toLocalFile() : file;
}

static qint64 nspUpdateVersion(const QString& path) {
    static const QRegularExpression kVerRx(QStringLiteral("\\[v(\\d+)\\]"), QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = kVerRx.match(QFileInfo(path).fileName());
    return m.hasMatch() ? m.captured(1).toLongLong() : -1;
}

QString GameSources::dlcSummary() const {
    if (dlcs_.isEmpty()) return {};
    if (dlcs_.size() == 1) return dlcs_.first();
    return QStringLiteral("%1 (%2 files)").arg(QFileInfo(dlcs_.first()).fileName()).arg(dlcs_.size());
}

void GameSources::take(const QString& file) {
    const QString path = localPath(file);
    const QFileInfo f(path);
    const QString name = f.fileName().toLower();
    if (f.isDir()) {
        scan(path);
        return;
    }
    if (name == "prod.keys") prodKeys_ = path;
    else if (name == "title.keys") titleKeys_ = path;
    else if (f.suffix().toLower() == "nsp" || f.suffix().toLower() == "xci" || f.suffix().toLower() == "nsz") {
        const bool isDlc = name.contains(QStringLiteral("0100c2500fc21"))
                        || name.contains(QStringLiteral("[dlc]"))
                        || name.contains(QStringLiteral("expansion"))
                        || name.contains(QStringLiteral("side order"))
                        || name.contains(QStringLiteral("inkopolis"));
        const bool isUpdate = name.contains(Game::updateID.toLower())
                           || name.contains("[upd]")
                           || name.contains("[up ");
        if (isDlc) {
            if (!dlcs_.contains(path)) dlcs_ << path;
        } else if (isUpdate) {
            if (update_.isEmpty() || nspUpdateVersion(path) >= nspUpdateVersion(update_)) {
                update_ = path;
            }
        } else if (name.contains(Game::titleID.toLower()) || name.contains("[base]")) {
            base_ = path;
        }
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
    const QString path = localPath(file);
    if (slot == "base") base_ = path;
    else if (slot == "update") update_ = path;
    else if (slot == "dlc") { addDlc(path); return; }
    else if (slot == "prodKeys") prodKeys_ = path;
    else if (slot == "titleKeys") titleKeys_ = path;
    emit changed();
}

void GameSources::addDlc(const QString& file) {
    const QString path = localPath(file);
    if (path.isEmpty() || dlcs_.contains(path)) return;
    dlcs_ << path;
    emit changed();
}

void GameSources::clearDlcs() {
    if (dlcs_.isEmpty()) return;
    dlcs_.clear();
    emit changed();
}

Preparer::Preparer(QObject* parent) : QObject(parent) {}

QString Preparer::started() const { return started_.isValid() ? QLocale().toString(started_.time(), QLocale::ShortFormat) : QString(); }

int Preparer::jobs() {
    const int threads = qMax(2, QThread::idealThreadCount());
    bool envOk = false;
    const int envJobs = qEnvironmentVariableIntValue("INKYPAINT_JOBS", &envOk);
    if (envOk && envJobs > 0) return qBound(1, envJobs, threads * 2);

    qint64 totalGb = 0;
#ifdef Q_OS_WIN
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof(m);
    if (GlobalMemoryStatusEx(&m)) {
        totalGb = qint64((m.ullTotalPhys + (512ULL << 20)) >> 30);
    }
#elif defined(Q_OS_LINUX)
    QFile meminfo(QStringLiteral("/proc/meminfo"));
    if (meminfo.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!meminfo.atEnd()) {
            const QByteArray line = meminfo.readLine();
            if (line.startsWith("MemTotal:")) {
                const QList<QByteArray> parts = line.simplified().split(' ');
                if (parts.size() >= 2) {
                    const qint64 kb = parts[1].toLongLong();
                    if (kb > 0) totalGb = (kb + (512LL << 10)) >> 20;
                }
                break;
            }
        }
    }
#endif
    if (totalGb > 0) {
        // Reserve ~2 GB for OS/launcher; each Clang AOT job uses ~0.5-1.0 GB once giant
        // *_o0_* chunks compile at -O0 without RT_FORCE_INLINE.
        if (totalGb <= 8) return qBound(2, int(totalGb - 2), threads);
        return int(qBound<qint64>(4, totalGb - 2, qint64(threads)));
    }
    return threads;
}

void Preparer::start(const GameSources* sources, const GamePaths& paths, bool recompileOnly, bool applyGrid0Mods, const QString& modsOff, bool allowDamaged) {
    if (running()) return;
    if (!Bundled::isComplete()) {
#ifdef Q_OS_WIN
        fail(uiMessage("Bundled build toolchain is incomplete (missing: %1). Make sure you extracted the entire Inkypaint-win64 zip folder and ran inkypaint.exe from inside it.", Bundled::missingDescription()));
#else
        fail(uiMessage("Build toolchain is incomplete (missing: %1).", Bundled::missingDescription()));
#endif
        return;
    }
    cancelled_ = false;
    damagedCount_ = 0;
    damagedFiles_.clear();
    log_.clear();
    emit logChanged();
    started_ = QDateTime::currentDateTime();
    fraction_ = 0.02;
    paths_ = paths;
    QDir().mkpath(paths_.workDir());

    QStringList args;
    args << Bundled::prepareScript()
         << "--work-dir" << paths_.workDir()
         << "--jobs" << QString::number(jobs())
         << "--progress" << "json";

    if (!Bundled::toolchainRoot().isEmpty()) args << "--toolchain-dir" << Bundled::toolchainRoot();
    if (!Bundled::nxExtract().isEmpty()) args << "--nx-extract" << Bundled::nxExtract();
    if (!Bundled::dmshXlate().isEmpty()) args << "--dmsh-xlate" << Bundled::dmshXlate();

    bool keysPassed = false;
    if (recompileOnly) {
        args << "--recompile-only";
        if (paths_.isPrepared()) args << "--skip-shaders";
        phase_ = "recompiling";
        detail_ = uiMessage("Recompiling x86-64 AOT + Vulkan build");
    } else if (sources && sources->complete()) {
        args << "--base" << sources->base_
             << "--update" << sources->update_
             << "--keys" << sources->prodKeys_;
        keysPassed = true;
        if (allowDamaged) args << "--allow-damaged";
        phase_ = "extracting";
        detail_ = uiMessage("Extracting NSP packages");
    } else if (!paths_.sourceFolder.isEmpty()) {
        args << "--decrypted" << paths_.sourceFolder;
        phase_ = "extracting";
        detail_ = uiMessage("Preparing from decrypted folder");
    } else if (paths_.isExtracted()) {
        args << "--recompile-only";
        if (paths_.isPrepared()) args << "--skip-shaders";
        phase_ = "recompiling";
        detail_ = uiMessage("Recompiling x86-64 AOT + Vulkan build");
    } else {
        fail(uiMessage("Choose the base game NSP, update 12.0.1 (or 11.3.0) NSP, and prod.keys (or an already-prepared folder) first."));
        return;
    }

    if (sources && !sources->dlcs_.isEmpty()) {
        if (!keysPassed && !sources->prodKeys_.isEmpty()) {
            args << "--keys" << sources->prodKeys_;
        }
        for (const QString& dlcPath : sources->dlcs_) {
            if (!dlcPath.isEmpty()) args << "--dlc" << dlcPath;
        }
    }

    if (QFileInfo(paths_.modsDir()).isDir()) {
        QString effectiveOff = modsOff;
        if (!applyGrid0Mods) {
            QStringList offList = effectiveOff.split('/', Qt::SkipEmptyParts);
            for (const QString& entry : QDir(paths_.modsDir()).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                if (entry.startsWith(QStringLiteral("grid0plus-")) && !offList.contains(entry)) {
                    offList << entry;
                }
            }
            effectiveOff = offList.join('/');
        }
        args << "--mods-dir" << paths_.modsDir();
        if (!effectiveOff.isEmpty()) args << "--mods-off" << effectiveOff;
    } else if (applyGrid0Mods && Grid0Patches::installed(paths_)) {
        args << "--grid0-mods" << paths_.modsDir();
    }

    emit changed();

    process_ = new QProcess(this);
    process_->setProgram(Bundled::python());
    process_->setArguments(args);
    process_->setProcessEnvironment(Bundled::environment(false));
    process_->setProcessChannelMode(QProcess::MergedChannels);
    append("> " + QFileInfo(Bundled::python()).fileName() + " " + args.join(' '));

    connect(process_, &QProcess::readyReadStandardOutput, this, [this] { consume(process_->readAllStandardOutput()); });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) fail(uiMessage("The bundled compiler toolchain couldn't start: %1", process_->errorString()));
    });
    connect(process_, &QProcess::finished, this, [this](int status, QProcess::ExitStatus how) {
        consume(process_->readAllStandardOutput());
        if (!partial_.trimmed().isEmpty()) {
            logDirty_ = false;
            parse(partial_);
            if (logDirty_) {
                logDirty_ = false;
                emit logChanged();
            }
        }
        partial_.clear();
        process_->deleteLater();
        process_ = nullptr;
        if (cancelled_) {
            fail(uiMessage("Stopped. Preparing again picks up where it stopped."));
            return;
        }
        if (status != 0 || how != QProcess::NormalExit) {
            if (phase_ != "failed") {
                QString last;
                for (int i = log_.size() - 1; i >= 0 && last.isEmpty(); --i)
                    if (log_[i].contains("error", Qt::CaseInsensitive) || log_[i].contains("failed", Qt::CaseInsensitive))
                        last = log_[i];
                if (last.isEmpty()) fail(uiMessage("Preparation exited with status %1.", QString::number(status)));
                else fail(uiMessage("Preparation failed. Check Details for the compiler output."));
            }
            return;
        }
        if (paths_.isPrepared()) {
            fraction_ = 1.0;
            phase_ = "done";
            detail_ = uiMessage("Ready to play");
            emit changed();
            emit finished();
        } else {
            fail(uiMessage("Preparation finished without producing a playable build. Check Details."));
        }
    });
    process_->start();
}

void Preparer::useDamagedSample() {
    damagedCount_ = 44;
    damagedFiles_ = {QStringLiteral("/Model/Fld_AlternaEX03.bfres.zs"), QStringLiteral("/Model/Fld_AlternaEX04.bfres.zs"),
                     QStringLiteral("/Sound/Resource/Stream/Bgm_Alterna_Field.bwav"), QStringLiteral("/Sound/Resource/Stream/Bgm_Alterna_Boss01.bwav"),
                     QStringLiteral("/Sound/Resource/Stream/Bgm_Alterna_Boss02.bwav"), QStringLiteral("/Sound/Resource/SeGroup_Alterna.bars.zs"),
                     QStringLiteral("/Pack/Scene/Fld_AlternaEX03.pack.zs"), QStringLiteral("/Pack/Scene/Fld_AlternaEX04.pack.zs")};
    fail(uiMessage("%1 files of your game copy failed the hash check. Copy or download the NSP again, or continue anyway.", QString::number(damagedCount_)));
}

void Preparer::cancel() {
    cancelled_ = true;
    if (process_) process_->kill();
}

void Preparer::reset() {
    if (running()) return;
    phase_ = "idle";
    fraction_ = 0.0;
    failure_.clear();
    damagedCount_ = 0;
    damagedFiles_.clear();
    emit changed();
}

void Preparer::fail(const UiMessage& why) {
    phase_ = "failed";
    failure_ = why;
    emit changed();
    emit finished();
}

void Preparer::consume(const QByteArray& bytes) {
    static const QRegularExpression kLineSplit(QStringLiteral("[\r\n]"));
    partial_ += QString::fromUtf8(bytes);
    QStringList rows = partial_.split(kLineSplit);
    partial_ = rows.takeLast();
    logDirty_ = false;
    for (const QString& row : rows)
        if (!row.trimmed().isEmpty()) parse(row);
    if (logDirty_) {
        logDirty_ = false;
        emit logChanged();
    }
}

void Preparer::parse(const QString& row) {
    const QString t = row.trimmed();
    if (t.startsWith('{') && t.endsWith('}')) {
        const QJsonDocument doc = QJsonDocument::fromJson(t.toUtf8());
        if (doc.isObject()) {
            const QJsonObject o = doc.object();
            const QString ev = o.value("ev").toString();
            if (ev == "stage") {
                const QString name = o.value("name").toString();
                detail_ = UiMessage::source(o.value("detail").toString());
                if (name.contains("Extract", Qt::CaseInsensitive) && o.value("k").toInt() == 1) phase_ = "extracting";
                else phase_ = "recompiling";
                if (o.contains("frac") && !o.value("frac").isNull()) fraction_ = o.value("frac").toDouble();
                append("[" + QString::number(o.value("k").toInt()) + "/" + QString::number(o.value("n").toInt()) + "] " + name + ": " + o.value("detail").toString(), false);
                emit changed();
                return;
            }
            if (ev == "progress") {
                if (o.contains("frac")) fraction_ = o.value("frac").toDouble();
                if (!o.value("detail").toString().isEmpty()) detail_ = UiMessage::source(o.value("detail").toString());
                emit changed();
                return;
            }
            if (ev == "log") {
                const QString msg = o.value("msg").toString();
                // Track ninja [done/total] compilation progress automatically.
                static const QRegularExpression kNinjaRx(QStringLiteral("^\\[(\\d+)/(\\d+)\\]"));
                static const QRegularExpression kLiftRx(QStringLiteral("^([0-9,]+)/([0-9,]+)$"));
                const QRegularExpressionMatch m = kNinjaRx.match(msg);
                if (m.hasMatch()) {
                    const double done = m.captured(1).toDouble();
                    const double total = m.captured(2).toDouble();
                    if (total > 0) {
                        fraction_ = 0.25 + 0.40 * qBound(0.0, done / total, 1.0);
                        detail_ = uiMessage("Compiling game modules (%1/%2)", m.captured(1), m.captured(2));
                        emit changed();
                    }
                } else {
                    const QRegularExpressionMatch lm = kLiftRx.match(msg.trimmed());
                    if (lm.hasMatch()) {
                        const double done = QString(lm.captured(1)).remove(',').toDouble();
                        const double total = QString(lm.captured(2)).remove(',').toDouble();
                        if (total >= 1000) {
                            fraction_ = 0.15 + 0.10 * qBound(0.0, done / total, 1.0);
                            detail_ = uiMessage("Lifting AArch64 functions (%1/%2)", lm.captured(1), lm.captured(2));
                            emit changed();
                        }
                    }
                }
                append(msg, false);
                return;
            }
            if (ev == "damaged") {
                // nx_extract stopped on files that fail the NCA's hash check; the launcher asks whether to continue with --allow-damaged
                damagedCount_ = o.value("count").toInt();
                damagedFiles_.clear();
                for (const QJsonValue& f : o.value("files").toArray()) damagedFiles_ << f.toString();
                return;
            }
            if (ev == "error") {
                append(o.value("msg").toString(), false);
                if (damagedCount_ > 0)
                    fail(uiMessage("%1 files of your game copy failed the hash check. Copy or download the NSP again, or continue anyway.", QString::number(damagedCount_)));
                else
                    fail(uiMessage("Preparation failed. Check Details for the compiler output."));
                return;
            }
            if (ev == "done") {
                fraction_ = 1.0;
                detail_ = uiMessage("Ready to play");
                emit changed();
                return;
            }
        }
    }
    append(t, false);
}

void Preparer::append(const QString& row, bool emitSignal) {
    log_.append(row);
    if (log_.size() > 500) log_.erase(log_.begin(), log_.begin() + (log_.size() - 500));
    if (emitSignal) emit logChanged();
    else logDirty_ = true;
}
