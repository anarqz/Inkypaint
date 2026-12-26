// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

Item {
    id: root
    property bool animated: true
    property real strength: 1
    property color splashInk: Theme.primaryInk
    property color trailInk: Theme.secondaryInk
    property real drift: 0
    SequentialAnimation on drift {
        running: root.animated && root.visible && !app.playing
        loops: Animation.Infinite
        NumberAnimation { from: 0; to: 1; duration: 7000; easing.type: Easing.InOutSine }
        NumberAnimation { from: 1; to: 0; duration: 7000; easing.type: Easing.InOutSine }
    }
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0; color: Theme.backdropTop }
            GradientStop { position: 1; color: Theme.backdropBottom }
        }
    }
    Canvas {
        anchors.fill: parent
        visible: Theme.ink
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            ctx.fillStyle = "#874f89"
            ctx.beginPath()
            for (let y = 8; y < height; y += 9) {
                for (let x = 8; x < width; x += 9) {
                    const wave = 0.5 + 0.5 * Math.cos(x / 190 - y / 105)
                    const fade = Math.min(x / width + y / height, 1)
                    const radius = 0.45 + 1.75 * wave * fade
                    ctx.moveTo(x + radius, y)
                    ctx.arc(x, y, radius, 0, 2 * Math.PI)
                }
            }
            ctx.fill()
        }
        opacity: 0.29 * root.strength
    }
    Canvas {
        id: blooms
        visible: Theme.glass
        // Fixed-size texture, scaled to cover the pane
        width: 1440
        height: 960
        anchors.centerIn: parent
        anchors.horizontalCenterOffset: (root.drift - 0.5) * 18 * root.strength
        anchors.verticalCenterOffset: -(root.drift - 0.5) * 12 * root.strength
        scale: Math.max(root.width / width, root.height / height) * 1.06
        Connections {
            target: Theme
            function onGlassChanged() { if (Theme.glass) blooms.requestPaint() }
        }
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            const w = width, h = height
            const blobs = [
                { x: w * 0.82, y: h * 0.14, r: Math.max(w, h) * 0.48, c: Theme.primaryInk, a: 0.06 },
                { x: w * 0.14, y: h * 0.88, r: Math.max(w, h) * 0.44, c: Theme.secondaryInk, a: 0.10 },
                { x: w * 0.42, y: h * 0.46, r: Math.max(w, h) * 0.36, c: "#8e8e93", a: 0.025 }
            ]
            for (const b of blobs) {
                const g = ctx.createRadialGradient(b.x, b.y, 0, b.x, b.y, b.r)
                g.addColorStop(0, Qt.rgba(b.c.r, b.c.g, b.c.b, b.a))
                g.addColorStop(0.55, Qt.rgba(b.c.r, b.c.g, b.c.b, b.a * 0.45))
                g.addColorStop(1, Qt.rgba(b.c.r, b.c.g, b.c.b, 0))
                ctx.fillStyle = g
                ctx.fillRect(0, 0, w, h)
            }
        }
    }
    GlossyButtonBg {
        anchors.fill: parent
        visible: Theme.glossy
        color: Qt.rgba(1, 1, 1, 0.028)
        opacity: root.strength
        animate: root.animated && root.visible && !app.playing
    }
    SplatMark {
        visible: Theme.ink
        splat: "burst"
        color: Qt.rgba(root.splashInk.r, root.splashInk.g, root.splashInk.b, 0.42 * root.strength)
        size: root.height * 0.82
        angle: -16 + 3 * root.drift
        x: root.width * 0.93 - size / 2
        y: root.height * 0.21 - size / 2 + 10 * root.drift
    }
    SplatMark {
        visible: Theme.ink
        splat: "streak"
        color: Qt.rgba(root.trailInk.r, root.trailInk.g, root.trailInk.b, 0.36 * root.strength)
        size: root.height * 0.82
        angle: 22 - 3 * root.drift
        x: root.width * 0.36 - size / 2
        y: root.height * 0.98 - size / 2 - 12 * root.drift
    }
}
