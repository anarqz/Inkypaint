// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

// A cut-corner plate. Ink is rendered once per look by InkPlateProvider
// (inkpaint.cpp) and nine-sliced; Glass and Glossy use rounded layers of
// their own.
Item {
    id: plate
    property color fill: Theme.panel
    property color edge: Theme.rim
    property real cut: 12
    readonly property bool glossyNeutral: plate.fill.hslSaturation < 0.25
    readonly property int shownCut: Math.max(0, Math.round(Math.min(cut, (width - 1) / 2, (height - 1) / 2)))
    Behavior on fill { ColorAnimation { duration: 130; easing.type: Easing.OutCubic } }
    Behavior on edge { ColorAnimation { duration: 130; easing.type: Easing.OutCubic } }

    Rectangle {
        anchors.fill: parent
        visible: Theme.glass
        radius: Math.min(Math.max(0, plate.cut), width / 2, height / 2)
        color: plate.fill
        border.color: plate.edge
        border.width: 1
        antialiasing: true
    }
    Rectangle {
        id: glossyFill
        anchors.fill: parent
        visible: Theme.glossy && plate.fill.a > 0
        radius: Math.min(Math.max(0, plate.cut), width / 2, height / 2)
        gradient: Gradient {
            GradientStop {
                position: 0
                color: plate.glossyNeutral ? Qt.rgba(0.01, 0.01, 0.01, plate.fill.a) : Qt.darker(plate.fill, 2.4)
            }
            GradientStop {
                position: 1
                color: plate.glossyNeutral ? Qt.rgba(0.06, 0.06, 0.06, plate.fill.a) : Qt.lighter(plate.fill, 1.7)
            }
        }
        antialiasing: true
    }
    Rectangle {
        anchors.fill: parent
        visible: Theme.glossy && plate.edge.a > 0
        radius: glossyFill.radius
        color: "transparent"
        border.color: plate.edge
        border.width: 2.5
        antialiasing: true
    }
    BorderImage {
        anchors.fill: parent
        visible: Theme.ink && plate.width > 1 && plate.height > 1
        source: visible ? "image://inkplate/" + plate.fill.toString().slice(1) + "/" + plate.edge.toString().slice(1)
                          + "/" + plate.shownCut + "/" + Math.max(1, Screen.devicePixelRatio).toFixed(2) : ""
        border { left: plate.shownCut + 2; top: plate.shownCut + 2; right: plate.shownCut + 2; bottom: plate.shownCut + 2 }
        smooth: true
    }
}
