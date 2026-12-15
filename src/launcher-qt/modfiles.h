// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include "uimessage.h"
#include <QString>
#include <QStringList>

/// The game's mods on disk, as the nxnative runtime and recompiler read them: each a folder in
/// <workDir>/grid0-mods/, with a romfs/ or sdmc/ laid over the game's files at launch, and an exefs/
/// (replacement modules or .ips/.pchtxt patches) that a recompile bakes into the AOT executable.
/// QtCore only, so tests can build it standalone.
namespace ModFiles {
/// The mods in folder, sorted as the runtime lays them (by name, byte order): no files, hidden folders or links
QStringList list(const QString& folder);
/// mods_off= as a list, and back (names with a / between two)
bool isOff(const QString& off, const QString& name);
QString setOff(const QString& off, const QString& name, bool isOff);
/// What a mod brings: files over the game's RomFS/SDMC, and code the recompile has to take
bool hasSdmc(const QString& mod);
bool hasRomfs(const QString& mod);
bool hasCode(const QString& mod);
/// 64-bit FNV-1a stamp for the enabled ExeFS code mods (16 hex digits, "" when none changes code).
/// Matches dm/tools/grid0_ips.py::mods_exefs_stamp() and ScarletNX's snx_mods_stamp().
QString stamp(const QString& folder, const QString& off);
/// The stamp the game was last recompiled with (from pc/linked/mods.stamp, or legacy .abi file).
QString recorded(const QString& stampFile);

/// Where a download keeps its mods: every folder under base that holds a romfs/, sdmc/, or exefs/
/// (the folder itself, ModName/romfs, atmosphere/contents/<title ID>/romfs...), shallowest first, none inside another
QStringList roots(const QString& base);
/// Promote a single nested payload in an installed wrapper; never overwrite an existing payload.
UiMessage normalizeInstalled(const QString& mod);
/// A mod's folder name from a download's: no path separators, no leading dot, the title ID folder replaced by
/// fallback, and unused in folder (" 2", " 3"... added)
QString freeName(const QString& folder, const QString& wanted, const QString& fallback);
/// Copies root's romfs/, sdmc/, and exefs/ (whatever case they are named in) into the new mod folder to,
/// through a hidden folder renamed at the end, so the runtime never sees half a mod.
bool install(const QString& root, const QString& to, UiMessage* error, const QString& packageBase = {});
} // namespace ModFiles
