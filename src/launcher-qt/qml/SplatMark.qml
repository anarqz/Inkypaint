// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

// A splat mask tinted with an ink. InkMaskProvider (inkpaint.cpp) tints it
// once per color; resizing and rotating only scale the image.
Item {
    id: root
    property string splat: "burst" // burst, drip, streak
    property color color: Theme.purple
    property real size: 60
    property real angle: 0
    width: size
    height: size
    rotation: angle
    Image {
        anchors.fill: parent
        source: "image://inkmask/" + root.splat + "/" + root.color.toString().slice(1)
        fillMode: Image.PreserveAspectFit
        smooth: true
        mipmap: true
    }
}
