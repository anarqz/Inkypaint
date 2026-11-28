// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

/// Verified Splatoon 3 11.3.0 identity for nxnative x86-64 + Vulkan.
namespace Game {
inline const QString name = QStringLiteral("Splatoon 3");
inline const QString titleID = QStringLiteral("0100C2500FC20000");
inline const QString updateID = QStringLiteral("0100C2500FC20800");
inline const QString version = QStringLiteral("11.3.0");
}

/// Manages paths for an nxnative PC work directory, supporting both a launcher-managed
/// data folder (<data>/work/0100C2500FC20000) and a direct existing prepared folder
/// (such as ...\0100C2500FC20000-work containing extract/, pc/, pc-spv-light/, profile/).
struct GamePaths {
    QString data;
    QString titleID = Game::titleID;
    QString sourceFolder;

    bool raiders() const { return false; }
    QString name() const { return Game::name; }
    QString version() const { return Game::version; }

    static QString appData();
    static QString defaultData();
    static QString logs();
    /// Attempts to find an already-prepared local nxnative Splatoon 3 directory on this machine.
    static QString discoverExistingPrepared();

    /// Root nxnative work directory holding extract/, pc/, pc-spv-light/, profile/, pc-save/.
    QString workDir() const;
    QString extractDir() const;
    QString exefsDir() const;
    QString romfs() const;
    QString pcDir() const;
    QString linkedDir() const;
    QString executable() const;
    QString shaderDir() const;
    QString pipelineCache() const;
    QString profileFile() const;
    QString saveDir() const;
    QString modsDir() const;
    QString bcatDir() const;
    QString friendsFile() const;
    QString imagesDir() const;
    QString gameDir() const { return workDir(); }
    QString settings() const;
    QString gameLog() const;
    QStringList saveDirectories(const QString& layout = {}) const;

    bool isExtracted() const;
    bool isPrepared() const;
};

/// Locates the bundled portable toolchain (Python, clang++, cmake, ninja, nx_extract,
/// dmsh_xlate, and nxnative scripts/sources) beside the launcher, with dev-checkout fallback.
namespace Bundled {
QString nxnativeRoot();
QString toolchainRoot();
QString toolchainBin();
QString python();
QString prepareScript();
QString nxExtract();
QString dmshXlate();
QString defaultProfile();
bool isComplete();
QString missingDescription();
QProcessEnvironment environment(bool grid0Stdin = false);
}

qint64 freeSpace(const QString& path);
QString displayPath(const QString& path);
void revealInFileManager(const QString& path);
