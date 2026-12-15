// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

Item {
    id: root
    required property string name
    property int size: 24
    implicitWidth: size
    implicitHeight: size
    readonly property bool isMods: root.name === "mods"
    readonly property bool isControls: root.name === "controls"
    readonly property bool isCustom: isMods || isControls

    Image {
        anchors.fill: parent
        visible: !root.isCustom && root.name !== ""
        source: (!root.isCustom && root.name !== "") ? ("qrc:/inkypaint/assets/pixel-icons/" + root.name + ".png") : ""
        fillMode: Image.PreserveAspectFit
        smooth: false
    }
    Text {
        anchors.centerIn: parent
        visible: root.isMods
        text: "✚"
        color: "#ffffff"
        style: Text.Outline
        styleColor: "#1a1423"
        font.pixelSize: Math.round(root.size * 0.82)
        font.weight: Font.Black
    }
    // Crisp mini gamepad/controls icon matching the launcher's bold outline style
    Item {
        anchors.centerIn: parent
        visible: root.isControls
        width: root.size
        height: root.size
        Rectangle {
            anchors.centerIn: parent
            width: Math.round(root.size * 0.92)
            height: Math.round(root.size * 0.62)
            radius: Math.round(root.size * 0.26)
            color: "#ffffff"
            border.color: "#1a1423"
            border.width: Math.max(1, Math.round(root.size * 0.08))
            // Left D-pad cross
            Rectangle {
                x: Math.round(parent.width * 0.22)
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(2, Math.round(parent.height * 0.20))
                height: Math.max(5, Math.round(parent.height * 0.56))
                radius: 1
                color: "#1a1423"
            }
            Rectangle {
                x: Math.round(parent.width * 0.14)
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(5, Math.round(parent.height * 0.56))
                height: Math.max(2, Math.round(parent.height * 0.20))
                radius: 1
                color: "#1a1423"
            }
            // Right face buttons
            Rectangle {
                x: Math.round(parent.width * 0.68)
                y: Math.round(parent.height * 0.24)
                width: Math.max(3, Math.round(parent.height * 0.22))
                height: width
                radius: width / 2
                color: Theme.magenta
            }
            Rectangle {
                x: Math.round(parent.width * 0.56)
                y: Math.round(parent.height * 0.52)
                width: Math.max(3, Math.round(parent.height * 0.22))
                height: width
                radius: width / 2
                color: Theme.purple
            }
        }
    }
}
