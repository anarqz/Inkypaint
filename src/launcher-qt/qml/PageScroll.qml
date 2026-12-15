// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// A centered, scrollable column that keeps keyboard focus in view.
Item {
    id: root
    default property alias content: column.data
    readonly property bool compact: column.width < 540
    Flickable {
        id: flick
        anchors.fill: parent
        contentHeight: column.implicitHeight + 56
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        SmoothWheel { viewport: flick }
        ScrollBar.vertical: ScrollBar {}
        Connections {
            target: root.Window.window
            enabled: root.visible
            function onActiveFocusItemChanged() {
                if (!root.visible || !root.Window.window) return
                const item = root.Window.window.activeFocusItem
                if (!item) return
                let ancestor = item
                while (ancestor && ancestor !== column) ancestor = ancestor.parent
                if (!ancestor) return
                const point = item.mapToItem(column, 0, 0)
                if (point.y < flick.contentY) flick.contentY = Math.max(0, point.y + column.y - 12)
                else if (point.y + item.height + column.y > flick.contentY + flick.height)
                    flick.contentY = Math.min(Math.max(0, flick.contentHeight - flick.height), point.y + item.height + column.y - flick.height + 12)
            }
        }
        ColumnLayout {
            id: column
            spacing: 18
            width: Math.min(920, flick.width - 56)
            x: (flick.width - width) / 2
            y: 28
        }
    }
}
