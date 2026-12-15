// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

// Tint the alpha mask in a QImage so the ink also renders with Qt Quick's software backend.
Item {
    id: root
    property string splat: "burst" // burst, drip, streak
    property color color: Theme.purple
    property real size: 60
    property real angle: 0
    width: size
    height: size
    rotation: angle
    Canvas {
        id: mask
        anchors.fill: parent
        readonly property url source: "qrc:/inkypaint/assets/splat-" + root.splat + ".png"
        onSourceChanged: requestPaint()
        onImageLoaded: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        Connections {
            target: root
            function onColorChanged() { mask.requestPaint() }
        }
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            if (!isImageLoaded(source)) {
                if (!isImageLoading(source) && !isImageError(source))
                    loadImage(source)
                return
            }
            // Source dimensions of the three PNG masks in dist/launcher.
            const aspect = root.splat === "drip" ? 302 / 384
                : root.splat === "streak" ? 286 / 266 : 359 / 351
            const w = Math.min(width, height * aspect)
            const h = w / aspect
            ctx.save()
            ctx.drawImage(source, (width - w) / 2, (height - h) / 2, w, h)
            ctx.globalCompositeOperation = "source-in"
            ctx.fillStyle = root.color
            ctx.fillRect(0, 0, width, height)
            ctx.restore()
        }
    }
}
