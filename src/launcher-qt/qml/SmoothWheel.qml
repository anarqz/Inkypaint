// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

WheelHandler {
    id: wheel
    required property Flickable viewport
    target: null
    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
    enabled: viewport.contentHeight > viewport.height

    property NumberAnimation animation: NumberAnimation {
        id: glide
        target: wheel.viewport
        property: "contentY"
        duration: 150
        easing.type: Easing.OutCubic
    }
    property Connections movement: Connections {
        target: wheel.viewport
        function onMovementStarted() { glide.stop() }
    }

    onWheel: event => {
        const minimum = viewport.originY
        const maximum = minimum + Math.max(0, viewport.contentHeight - viewport.height)
        if (event.pixelDelta.y) {
            glide.stop()
            viewport.contentY = Math.max(minimum, Math.min(maximum, viewport.contentY - event.pixelDelta.y))
            return
        }
        if (!event.angleDelta.y) return
        const previous = glide.running ? glide.to : viewport.contentY
        glide.stop()
        glide.from = viewport.contentY
        glide.to = Math.max(minimum, Math.min(maximum, previous - event.angleDelta.y * 1.3))
        if (glide.from !== glide.to) glide.start()
    }
}
