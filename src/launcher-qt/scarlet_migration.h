// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QString>
#include <QStringList>

struct ScarletMigrationCandidate {
    QString sourceRoot;
    QString saveSource;
    QString settingsSource;
    QString modsSource;
    QString bcatSource;
    QString friendsSource;
    QString imagesSource;
    QString iconPacksSource;
    QString targetDataDir;

    bool valid() const {
        return !sourceRoot.isEmpty() && !targetDataDir.isEmpty() &&
               (!saveSource.isEmpty() || !settingsSource.isEmpty() || !modsSource.isEmpty() ||
                !bcatSource.isEmpty() || !friendsSource.isEmpty() || !imagesSource.isEmpty() ||
                !iconPacksSource.isEmpty());
    }

    QString summary() const;
};

namespace ScarletMigration {

/// Scan standard old ScarletNX Inkypaint directories (plus optional extra roots for testing)
/// and return the best candidate holding transferable user data.
/// Never selects an already-nxnative folder as the source, and always picks a distinct
/// targetDataDir so old ScarletNX executables can never be launched by new Inkypaint.
ScarletMigrationCandidate detect(const QStringList& extraSearchRoots = {},
                                 const QString& preferredTargetDataDir = {});

/// Copy saves, settings, user mods, BCAT, friends, images, and icon packs from a ScarletNX
/// directory into a fresh nxnative work directory under cand.targetDataDir.
/// Strictly skips all executables, shared libraries, and old ScarletNX binaries.
bool migrate(const ScarletMigrationCandidate& cand, QString* errorOut = nullptr);

} // namespace ScarletMigration
