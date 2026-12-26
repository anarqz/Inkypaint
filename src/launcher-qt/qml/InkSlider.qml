// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic

// A slider that moves in whole steps, drawn in the app's glass: a groove, the part taken, and a round handle. The
// caller sets from, to, stepSize and value, and takes the moves through onMoved
Slider {
    id: control
    snapMode: Slider.SnapAlways
    focusPolicy: Qt.StrongFocus
    implicitWidth: 300
    implicitHeight: 30
    leftPadding: 11
    rightPadding: 11
    topPadding: 4
    bottomPadding: 4

    background: Rectangle {
        x: control.leftPadding
        y: control.topPadding + (control.availableHeight - height) / 2
        width: control.availableWidth
        height: 6
        radius: 3
        color: Theme.track
        Rectangle {
            width: control.visualPosition * parent.width
            height: parent.height
            radius: 3
            color: Theme.lime
        }
    }
    handle: Rectangle {
        x: control.leftPadding + control.visualPosition * (control.availableWidth - width)
        y: control.topPadding + (control.availableHeight - height) / 2
        width: 22
        height: 22
        radius: 11
        color: control.pressed ? Theme.lime : (Theme.glass ? "#ffffff" : Theme.text)
        border.color: control.activeFocus ? Theme.lime : (Theme.glass ? Theme.rim : Theme.glassBorder)
        border.width: control.activeFocus ? 3 : 1
        Rectangle {
            anchors.centerIn: parent
            width: 6
            height: 6
            radius: 3
            color: Theme.glass ? (control.pressed ? "#ffffff" : Theme.highlight) : "#16112b"
        }
    }
}
