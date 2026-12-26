// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

PageScroll {
    id: page

    readonly property var controlsGroup: {
        var gs = app.settings.groups
        for (var i = 0; i < gs.length; i++) {
            if (gs[i].id === "Controls") return gs[i]
        }
        return { settings: [] }
    }

    Hero {
        title: qsTr("Controls")
        subtitle: qsTr("Visual keyboard & mouse remapper, native mouse camera, gamepad options, stick calibration, and dynamic button icons.")
        iconName: "controls"
        ink: Theme.purple
        angle: -10
    }
    Banner { visible: app.settings.error !== ""; text: app.settings.error; Layout.fillWidth: true }

    // 1. Visual Keyboard + Mouse Remapper
    HudCard {
        Layout.fillWidth: true
        heading: qsTr("Keyboard & Mouse Remapper")
        tint: Theme.lime
        KeyboardMouseMap {
            width: parent.width
            compact: page.compact
        }
    }

    // 2. Mouse Camera, Controller & Dynamic Button Icon Settings
    HudCard {
        Layout.fillWidth: true
        heading: qsTr("Mouse, Controller & Button Icons")
        tint: Theme.purple
        ColumnLayout {
            width: parent.width
            spacing: 6

            Repeater {
                model: page.controlsGroup.settings
                delegate: Item {
                    id: row
                    required property var modelData
                    readonly property string current: app.settings.revision >= 0 ? app.settings.value(modelData.key) : ""
                    readonly property bool stacked: page.compact && modelData.kind !== "toggle"
                    Layout.fillWidth: true
                    implicitHeight: fields.implicitHeight + 18
                    HudPlate { anchors.fill: parent; fill: Theme.night; cut: 7 }
                    GridLayout {
                        id: fields
                        anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 11; rightMargin: 11 }
                        columns: row.stacked ? 1 : 2
                        columnSpacing: 16
                        rowSpacing: 7
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            spacing: 2
                            InkText { text: row.modelData.title; font.weight: Font.DemiBold; Layout.fillWidth: true }
                            InkText { visible: row.modelData.detail !== ""; text: row.modelData.detail; kind: "caption"; Layout.fillWidth: true }
                        }
                        InkSwitch {
                            Accessible.name: row.modelData.title
                            visible: row.modelData.kind === "toggle"
                            checked: row.current !== "0"
                            onToggled: app.settings.set(row.modelData.key, checked ? "1" : "0")
                        }
                        InkChoice {
                            visible: row.modelData.kind === "choice" || row.modelData.kind === "iconpack"
                            Accessible.name: row.modelData.title
                            Layout.fillWidth: row.stacked
                            Layout.preferredWidth: 250
                            options: row.modelData.kind === "iconpack"
                                ? (app.settings.revision >= 0 ? app.settings.iconPacks() : [])
                                : row.modelData.options
                            current: row.current
                            onPicked: (value) => app.settings.set(row.modelData.key, value)
                        }
                        RowLayout {
                            visible: row.modelData.kind === "slider"
                            Layout.fillWidth: row.stacked
                            Layout.preferredWidth: 260
                            spacing: 8
                            InkSlider {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 200
                                from: row.modelData.min
                                to: row.modelData.max
                                stepSize: row.modelData.step > 0 ? row.modelData.step : 1
                                value: {
                                    var n = Number(row.current)
                                    return isNaN(n) ? row.modelData.min : Math.max(from, Math.min(to, n))
                                }
                                onMoved: app.settings.set(row.modelData.key, String(Math.round(value)))
                            }
                            InkText {
                                Layout.preferredWidth: 46
                                horizontalAlignment: Text.AlignRight
                                font.family: Theme.mono
                                font.weight: Font.DemiBold
                                text: row.current + (row.modelData.unit || "")
                            }
                        }
                    }
                }
            }
        }
    }

    // 3. Joystick calibration: the sticks' recorded travel boundary, saved beside the
    // settings file and applied by the runtime while playing.
    HudCard {
        Layout.fillWidth: true
        heading: qsTr("Joystick Calibration")
        tint: Theme.lime
        StickCalibrationCard {
            width: parent.width
            compact: page.compact
        }
    }
}
