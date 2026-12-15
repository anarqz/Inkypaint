// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Launcher actions share the same cut-corner surface and focus indicator.
Button {
    id: control
    property bool prominent: false
    property color tint: destructive ? Theme.purple : Theme.highlight
    property bool large: false
    property bool destructive: false
    property string iconText: "" // a glyph before the text
    property string iconName: ""
    property bool onInk: false
    font.family: Theme.family
    font.pixelSize: large ? 18 : 14
    font.weight: prominent ? Font.Bold : Font.DemiBold
    leftPadding: large ? 26 : 16
    rightPadding: large ? 26 : 16
    topPadding: large ? 13 : 8
    bottomPadding: large ? 13 : 8
    hoverEnabled: true
    focusPolicy: Qt.StrongFocus
    readonly property color actionFill: down ? Qt.darker(tint, 1.2) : hovered ? Qt.lighter(tint, 1.12) : tint
    readonly property bool darkText: prominent && Theme.luminance(actionFill) > 0.18
    contentItem: Item {
        implicitWidth: contents.implicitWidth
        implicitHeight: contents.implicitHeight

        RowLayout {
            id: contents
            anchors.centerIn: parent
            width: Math.min(parent.width, implicitWidth)
            spacing: 8
            PixelIcon {
                name: control.iconName
                size: control.large ? 24 : 20
                visible: name !== ""
            }
            Text {
                visible: control.iconText !== ""
                text: control.iconText
                font: control.font
                color: label.color
            }
            Text {
                id: label
                visible: text !== ""
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: control.text
                font: control.font
                color: control.destructive && !control.prominent ? "#ff8a8a"
                     : control.prominent ? (control.darkText ? "#000" : "#fff") : Theme.text
                elide: Text.ElideRight
            }
        }
    }
    background: HudPlate {
        cut: control.large ? 12 : 8
        fill: control.prominent ? control.actionFill
              : control.down ? "#493a55" : control.hovered ? "#3a3045"
              : control.onInk ? Theme.night : Theme.panelRaised
        edge: control.activeFocus ? Theme.lime : control.prominent ? Qt.lighter(control.tint, 1.25) : Theme.rim
        Behavior on fill { ColorAnimation { duration: 130; easing.type: Easing.OutCubic } }
    }
    opacity: enabled ? 1 : 0.45
}
