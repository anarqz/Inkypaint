// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Layouts

Item {
    id: root
    property string heading: ""
    property color tint: "transparent"
    default property alias content: inner.data
    property real padding: 16
    implicitHeight: inner.y + inner.height + padding

    HudPlate {
        anchors.fill: parent
        cut: 16
        fill: Theme.glass || Theme.glossy ? Theme.panel : (root.tint.a > 0 ? Qt.tint(Theme.panel, Qt.rgba(root.tint.r, root.tint.g, root.tint.b, 0.09)) : Theme.panel)
        edge: Theme.glossy ? "transparent" : Theme.glass ? Theme.rim : (root.tint.a > 0 ? Qt.tint(Theme.rim, Qt.rgba(root.tint.r, root.tint.g, root.tint.b, 0.38)) : Theme.rim)
    }
    RowLayout {
        id: caption
        visible: root.heading !== ""
        x: root.padding
        y: root.padding
        width: root.width - 2 * root.padding
        spacing: 10
        Rectangle {
            Layout.preferredWidth: 4
            Layout.preferredHeight: 18
            color: Theme.glass ? Qt.rgba(1, 1, 1, 0.28) : (root.tint.a > 0 ? root.tint : Theme.purple)
        }
        InkText {
            text: root.heading
            kind: "ink"
            inkSize: 19
            Layout.fillWidth: true
        }
    }
    Item {
        id: inner
        x: root.padding
        y: root.padding + (caption.visible ? caption.implicitHeight + 12 : 0)
        width: root.width - 2 * root.padding
        height: childrenRect.height
    }
}
