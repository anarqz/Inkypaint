// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

// Text in the app's type: kind body, secondary, caption, headline, title (bold), ink (the game's loud display type,
// black and slanted), ink text type in modern skin is non custom font.
Text {
    property string kind: "body"
    property real inkSize: 30
    color: kind === "secondary" || kind === "caption" ? Theme.secondary : Theme.text
    font.family: kind === "ink" ? Theme.titleFamily : Theme.family
    font.pixelSize: kind === "caption" ? 12 : kind === "headline" ? 16 : kind === "title" ? 20 : kind === "ink" ? inkSize : 14
    font.weight: kind === "ink" && !Theme.glass && !Theme.hasDisplayFont ? Font.Black
               : kind === "ink" && Theme.glass ? Font.Bold
               : kind === "title" ? Font.Bold : kind === "headline" ? Font.DemiBold : Font.Normal
    font.italic: kind === "ink" && !Theme.glass && !Theme.hasDisplayFont
    wrapMode: Text.Wrap
}
