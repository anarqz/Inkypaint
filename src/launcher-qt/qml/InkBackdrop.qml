// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

// Halftone texture with an ink accent at opposite corners.
Item {
    id: root
    property bool animated: true
    property real strength: 1
    property color splashInk: Theme.primaryInk
    property color trailInk: Theme.secondaryInk
    property real drift: 0
    SequentialAnimation on drift {
        running: root.animated && root.visible && root.Window.active && !app.playing
        loops: Animation.Infinite
        NumberAnimation { from: 0; to: 1; duration: 7000; easing.type: Easing.InOutSine }
        NumberAnimation { from: 1; to: 0; duration: 7000; easing.type: Easing.InOutSine }
    }
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0; color: Theme.backdrop }
            GradientStop { position: 1; color: Qt.tint(Theme.backdrop, "#243e2456") }
        }
    }
    Canvas {
        anchors.fill: parent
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
    SplatMark {
        splat: "burst"
        color: Qt.rgba(root.splashInk.r, root.splashInk.g, root.splashInk.b, 0.42 * root.strength)
        size: root.height * 0.82
        angle: -16 + 3 * root.drift
        x: root.width * 0.93 - size / 2
        y: root.height * 0.21 - size / 2 + 10 * root.drift
    }
    SplatMark {
        splat: "streak"
        color: Qt.rgba(root.trailInk.r, root.trailInk.g, root.trailInk.b, 0.36 * root.strength)
        size: root.height * 0.82
        angle: 22 - 3 * root.drift
        x: root.width * 0.36 - size / 2
        y: root.height * 0.98 - size / 2 - 12 * root.drift
    }
}
