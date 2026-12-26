// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

// for s1 like looks
Item {
    id: root
    property color color: "#000000"
    property real radius: 0
    property bool animate: true
    property bool colorTransition: true
    property bool active: true
    property real drift: 0
    property var pattern: []
    Behavior on color { enabled: root.colorTransition; ColorAnimation { duration: 180; easing.type: Easing.OutCubic } }

    function rebuild() {
        const w = Math.max(1, width)
        const h = Math.max(1, height)
        const spacing = 0.28 * h
        const cols = Math.max(3, Math.round(w / spacing))
        const step = w / cols
        const list = []
        for (let row = 0; row < 3; ++row) {
            for (let i = 0; i <= cols; ++i) {
                const phase = row * 1.7
                const wave = Math.sin(i * 1.9 + phase)
                const r = h * (0.085 + 0.060 * (0.5 + 0.5 * Math.sin(i * 2.3 + phase * 1.3)))
                const x = (i + (row % 2 === 0 ? 0.5 : 0)) * step
                const y = h * (0.22 + 0.28 * row) + h * 0.04 * wave
                list.push({ x: x / w, y: y / h, r: r / h })
            }
        }
        pattern = list
    }
    onWidthChanged: rebuild()
    onHeightChanged: rebuild()
    Component.onCompleted: rebuild()
    SequentialAnimation on drift {
        running: root.animate && root.visible && root.active
        loops: Animation.Infinite
        NumberAnimation { from: -0.018; to: 0.018; duration: 7000; easing.type: Easing.InOutSine }
        NumberAnimation { from: 0.018; to: -0.018; duration: 7000; easing.type: Easing.InOutSine }
    }
    Canvas {
        id: canvas
        anchors.fill: parent
        visible: root.active
        property color paintColor: root.color
        property real paintDrift: root.drift
        property var paintPattern: root.pattern
        onPaintColorChanged: requestPaint()
        onPaintDriftChanged: requestPaint()
        onPaintPatternChanged: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onVisibleChanged: if (visible) requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            const w = width
            const h = height
            ctx.clearRect(0, 0, w, h)
            if (w <= 1 || h <= 1)
                return
            ctx.save()
            const r = Math.max(0, Math.min(root.radius, w / 2, h / 2))
            if (r > 0) {
                ctx.beginPath()
                ctx.moveTo(r, 0)
                ctx.lineTo(w - r, 0)
                ctx.arc(w - r, r, r, -Math.PI / 2, 0)
                ctx.lineTo(w, h - r)
                ctx.arc(w - r, h - r, r, 0, Math.PI / 2)
                ctx.lineTo(r, h)
                ctx.arc(r, h - r, r, Math.PI / 2, Math.PI)
                ctx.lineTo(0, r)
                ctx.arc(r, r, r, Math.PI, 1.5 * Math.PI)
                ctx.closePath()
                ctx.clip()
            }
            ctx.fillStyle = paintColor
            for (const p of paintPattern) {
                const cx = (p.x + paintDrift) * w
                const cy = p.y * h
                const radius = Math.max(0.5, p.r * h)
                ctx.beginPath()
                ctx.arc(cx, cy, radius, 0, 2 * Math.PI)
                ctx.fill()
            }
            ctx.restore()
        }
    }
}
