// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Layouts

HudPlate {
    id: root
    property string title
    property string hint
    property string path
    signal choose()
    Layout.fillWidth: true
    implicitHeight: row.implicitHeight + 16
    cut: 7
    fill: Theme.night
    RowLayout {
        id: row
        anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 10; rightMargin: 9 }
        spacing: 9
        Rectangle {
            implicitWidth: 6
            implicitHeight: 6
            radius: 3
            color: root.path === "" ? Theme.tertiary : Theme.lime
        }
        ColumnLayout {
            spacing: 2
            Layout.fillWidth: true
            InkText { text: root.title; font.weight: Font.DemiBold; Layout.fillWidth: true }
            InkText {
                text: root.path === "" ? root.hint : root.path.split(/[\\/]/).pop()
                kind: "caption"
                elide: Text.ElideMiddle
                wrapMode: Text.NoWrap
                Layout.fillWidth: true
            }
        }
        InkButton {
            text: root.path === "" ? qsTr("Choose…") : qsTr("Change…")
            Accessible.name: (root.path === "" ? qsTr("Choose %1") : qsTr("Change %1")).arg(root.title)
            onClicked: root.choose()
        }
    }
}
