// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QUrl>

/// Verified Splatoon 3 identity for nxnative x86-64 + Vulkan (12.0.1 and 11.3.0).
namespace Game {
inline const QString name = QStringLiteral("Splatoon 3");
inline const QString titleID = QStringLiteral("0100C2500FC20000");
inline const QString updateID = QStringLiteral("0100C2500FC20800");
inline const QString version = QStringLiteral("12.0.1");
}

/// A start by a game library (`--library DIR`, scripts/launcher_cli.py): DIR has the game (work/), save/, mods/, logs/,
/// inkypaint.ini and this launcher's own preferences, and stays the folder in use. `plugins` are the mods that may run
/// code (dm/pc/PLUGINS.md); they take the game online, so LinkSol's pages are not shown.
namespace Library {
void use(const QString& folder, const QStringList& plugins);
bool active();
QString folder();
/// Those of the plugins whose mod is installed.
QStringList plugins();
}

/// Manages paths for an nxnative PC work directory, supporting both a launcher-managed
/// data folder (<data>/work/0100C2500FC20000) and a direct existing prepared folder
/// (such as ...\0100C2500FC20000-work containing extract/, pc/, pc-spv-light/, profile/).
struct GamePaths {
    QString data;
    QString titleID = Game::titleID;
    QString sourceFolder;

    bool raiders() const { return false; }
    bool library() const { return Library::active() && data == Library::folder(); }
    QString name() const { return Game::name; }
    QString detectedBuildId() const;
    /// The installed game's version: 12.0.1 or 11.3.0 for the supported builds, the game's own
    /// display version for any other build, and Game::version while nothing is installed.
    QString version() const;
    /// The display version the game's control.nacp gives (empty when it is not extracted).
    QString displayVersion() const;
    /// False when an installed build is not one LinkSol online play supports
    /// (Grid0::supportedBuilds); true for a supported build or when nothing is installed.
    bool onlineSupported() const;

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
    QString aocDir() const;
    QString pcDir() const;
    QString linkedDir() const;
    QString executable() const;
    QString shaderDir() const;
    QString pipelineCache() const;
    QString profileFile() const;
    QString saveDir() const;
    QString modsDir() const;
    QString modsStampFile() const;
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
QString iconPacksDir();
bool isComplete();
QString missingDescription();
QProcessEnvironment environment(bool grid0Stdin = false);
}

qint64 freeSpace(const QString& path);
QString displayPath(const QString& path);
void revealInFileManager(const QString& path);
void openExternalUrl(const QUrl& url);
