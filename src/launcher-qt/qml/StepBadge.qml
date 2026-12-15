// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

HudPlate {
    id: badge
    property int number: 1
    property color color: Theme.purple
    property bool done: false
    implicitWidth: 34
    implicitHeight: 30
    cut: 7
    fill: done ? Theme.lime : Theme.night
    edge: done ? Theme.lime : color
    Text {
        anchors.centerIn: parent
        text: badge.done ? "✓" : badge.number
        color: badge.done ? Theme.night : Theme.text
        font.family: badge.done ? Theme.family : Theme.displayFamily
        font.pixelSize: 16
        font.weight: Font.Bold
    }
}
