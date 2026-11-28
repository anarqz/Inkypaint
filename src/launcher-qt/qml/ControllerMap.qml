// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
ColumnLayout {
    Repeater {
        model: [
            { key: "south", title: QT_TR_NOOP("Bottom (A / Cross)") },
            { key: "east", title: QT_TR_NOOP("Right (B / Circle)") },
            { key: "west", title: QT_TR_NOOP("Left (X / Square)") },
            { key: "north", title: QT_TR_NOOP("Top (Y / Triangle)") },
            { key: "lb", title: QT_TR_NOOP("Left bumper") },
            { key: "rb", title: QT_TR_NOOP("Right bumper") },
            { key: "lt", title: QT_TR_NOOP("Left trigger") },
            { key: "rt", title: QT_TR_NOOP("Right trigger") },
            { key: "ls", title: QT_TR_NOOP("Left stick click") },
            { key: "rs", title: QT_TR_NOOP("Right stick click") },
            { key: "back", title: QT_TR_NOOP("Back / Share") },
            { key: "start", title: QT_TR_NOOP("Start / Options") },
            { key: "up", title: QT_TR_NOOP("D-pad up") },
            { key: "down", title: QT_TR_NOOP("D-pad down") },
            { key: "left", title: QT_TR_NOOP("D-pad left") },
            { key: "right", title: QT_TR_NOOP("D-pad right") }
        ]
        delegate: RowLayout {
            required property var modelData
            Layout.fillWidth: true
            InkText { text: qsTr(modelData.title); Layout.fillWidth: true }
            InkChoice {
                options: ["A", "B", "X", "Y", "L", "R", "ZL", "ZR", "Plus", "Minus", "L3", "R3", "Up", "Down", "Left", "Right", "None"].map(v => ({value: v, label: v}))
                current: app.settings.revision >= 0 ? app.settings.controllerValue(modelData.key) : ""
                onPicked: value => app.settings.setControllerMapping(modelData.key, value)
            }
        }
    }
}
