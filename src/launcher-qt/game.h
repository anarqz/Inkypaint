// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QProcessEnvironment>
#include <QString>

/// The verified Splatoon 3 identity; GamePaths selects the active supported game.
namespace Game {
inline const QString name = QStringLiteral("Splatoon 3");
inline const QString titleID = QStringLiteral("0100C2500FC20000");
inline const QString updateID = QStringLiteral("0100C2500FC20800");
inline const QString version = QStringLiteral("12.0.1");
}

/// Where a game's files live: ScarletNX's data folder (its --data), with the extraction in work/ and the recompiled
/// game, its settings and its log in recompiled/<title ID>/. As the Mac launcher's GamePaths (src/launcher)
struct GamePaths {
    QString data;
    QString titleID = Game::titleID;
    QString sourceFolder;
    QString sourcePackage;
    bool raiders() const { return titleID == QStringLiteral("0400380020056000"); }
    QString name() const { return raiders() ? QStringLiteral("Splatoon Raiders") : Game::name; }
    QString version() const { return raiders() ? QStringLiteral("Experimental") : Game::version; }

    static QString appData();     // %LOCALAPPDATA%\inkypaint, ~/.local/share/inkypaint
    static QString defaultData(); // appData()/data
    static QString logs();        // appData()/logs

    QString work() const;
    QString recompiled() const;
    QString gameDir() const;
    QString executable() const; // the game's copy of the runtime, named after it (.exe on Windows)
    QString code() const;       // the game's recompiled code, beside it
    QString settings() const;
    QString kindDir(const QString& xdgVariable, const QString& fallback) const;
    QString gameLog() const;

    // Where the runtime keeps this game's saves. save_layout=global (the default) is one save/ folder of every game's,
    // in the runtime's own user folder or a .scarletnx folder above the game, never in the launcher's data folder:
    // save/user.<user ID>/<title ID>/. save_layout=game is <title ID>_data/save in the game's folder. A save the other
    // layout holds is played where it is, so both are listed when both hold one, the layout's own first
    static QString runtimeUserData(); // <XDG data>/scarletnx, %APPDATA%\scarletnx, ~/Library/Application Support/scarletnx
    QString sharedSaveDirectory() const;
    QStringList saveDirectories(const QString& layout) const;

    bool isExtracted() const; // exefs/main and romfs/ are both there
    bool isPrepared() const;  // the runtime's copy and the game's code: a recompile deletes the old code first
};

/// What the launcher carries beside itself (scripts/package-windows.sh puts it there): the runtime, runtime/scarletnx(.exe).
/// INKYPAINT_RUNTIME points at a build instead, for a run from the build folder
namespace Bundled {
QString runtimeIn(const QString& applicationDirectory);
QString runtime();
bool isComplete();
QProcessEnvironment environment(bool linksolStdin = false);
}

/// Bytes free on the volume of path (or of its nearest existing parent), -1 when unknown
qint64 freeSpace(const QString& path);
/// A path for people: the home folder as ~ (Linux), native separators (Windows)
QString displayPath(const QString& path);
/// Shows path in the file manager (Explorer selects it)
void revealInFileManager(const QString& path);
