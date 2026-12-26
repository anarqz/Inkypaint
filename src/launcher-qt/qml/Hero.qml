// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Layouts

// A page heading with a pixel icon centered over a splat.
HudCard {
    id: root
    property string title
    property string subtitle
    required property string iconName
    property color ink: Theme.purple
    property real angle: -12
    tint: ink
    padding: 12
    Layout.fillWidth: true
    RowLayout {
        width: parent.width
        spacing: 14
        Item {
            implicitWidth: 74
            implicitHeight: 74
            SplatMark {
                id: burst
                visible: Theme.ink
                anchors.centerIn: parent
                splat: "burst"
                color: root.ink
                size: 74
                angle: root.angle
            }
            PixelIcon {
                name: root.iconName
                size: 30
                anchors.centerIn: parent
                // In the ink skin the burst's ink is centered slightly left of the PNG's midpoint.
                anchors.horizontalCenterOffset: Theme.roundIcons ? 0 : -0.055 * burst.size * Math.cos(root.angle * Math.PI / 180)
                anchors.verticalCenterOffset: Theme.roundIcons ? 0 : -0.055 * burst.size * Math.sin(root.angle * Math.PI / 180)
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4
            InkText { text: root.title; kind: "ink"; inkSize: 28; Layout.fillWidth: true }
            InkText { text: root.subtitle; kind: "secondary"; Layout.fillWidth: true }
        }
    }
}
