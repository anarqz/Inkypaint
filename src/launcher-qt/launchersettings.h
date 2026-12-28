// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QString>

// Import settings written before the launcher had an organization, without
// overwriting preferences already saved under its stable identity.
void initializeLauncherIdentity();
void migrateLauncherSettings();
// A file in `folder` in place of the user's own settings, for a game library's copy.
void keepLauncherSettingsIn(const QString& folder);
