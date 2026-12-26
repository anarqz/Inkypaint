// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

// A splat mask tinted with an ink. InkMaskProvider (inkpaint.cpp) tints it
// once per color; Glass and Glossy use a round one-color circle instead.
Item {
    id: root
    property string splat: "burst" // burst, drip, streak
    property color color: Theme.purple
    property real size: 60
    property real angle: 0
    width: size
    height: size
    rotation: angle

    Rectangle {
        anchors.fill: parent
        radius: width / 2
        color: root.color
        visible: Theme.roundIcons
    }
    Image {
        anchors.fill: parent
        visible: Theme.ink
        source: "image://inkmask/" + root.splat + "/" + root.color.toString().slice(1)
        fillMode: Image.PreserveAspectFit
        smooth: true
        mipmap: true
    }
}
