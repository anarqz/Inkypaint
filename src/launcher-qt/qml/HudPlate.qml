// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

Item {
    id: plate
    property color fill: Theme.panel
    property color edge: Theme.rim
    property real cut: 12
    readonly property bool glossyNeutral: plate.fill.hslSaturation < 0.25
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
        border.width: Theme.glossy ? 2.5 : 1
        antialiasing: true
    }
    Canvas {
        id: surface
        anchors.fill: parent
        visible: Theme.ink
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        Connections {
            target: plate
            function onFillChanged() { surface.requestPaint() }
            function onEdgeChanged() { surface.requestPaint() }
            function onCutChanged() { surface.requestPaint() }
        }
        Connections {
            target: Theme
            function onInkChanged() { surface.requestPaint() }
        }
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            if (width <= 1 || height <= 1)
                return
            const right = width - 0.5
            const bottom = height - 0.5
            const cut = Math.max(0, Math.min(plate.cut, (width - 1) / 2, (height - 1) / 2))
            ctx.beginPath()
            ctx.moveTo(0.5 + cut, 0.5)
            ctx.lineTo(right, 0.5)
            ctx.lineTo(right, bottom - cut)
            ctx.lineTo(right - cut, bottom)
            ctx.lineTo(0.5, bottom)
            ctx.lineTo(0.5, 0.5 + cut)
            ctx.closePath()
            ctx.fillStyle = plate.fill
            ctx.fill()
            ctx.lineWidth = 1
            ctx.lineJoin = "bevel"
            ctx.strokeStyle = plate.edge
            ctx.stroke()
        }
    }
}
