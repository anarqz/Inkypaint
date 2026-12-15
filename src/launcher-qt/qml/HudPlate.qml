// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

Item {
    id: plate
    property color fill: Theme.panel
    property color edge: Theme.rim
    property real cut: 12
    Canvas {
        id: surface
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        Connections {
            target: plate
            function onFillChanged() { surface.requestPaint() }
            function onEdgeChanged() { surface.requestPaint() }
            function onCutChanged() { surface.requestPaint() }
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
