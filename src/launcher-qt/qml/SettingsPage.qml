// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

PageScroll {
    id: page
    Hero {
        title: qsTr("Settings")
        subtitle: qsTr("Player profile, display, graphics quality, LAN play, and launcher preferences.")
        iconName: "settings"
        ink: Theme.magenta
        angle: 14
    }
    Banner { visible: app.settings.error !== ""; text: app.settings.error; Layout.fillWidth: true }

    HudCard {
        Layout.fillWidth: true
        heading: qsTr("Appearance")
        tint: Theme.primaryInk

        ColorDialog {
            id: colorPicker
            property string colorKey
            title: qsTr("Color")
            onAccepted: app.setAppearanceColor(colorKey, selectedColor)
        }
        ColumnLayout {
            width: parent.width
            spacing: 8
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    spacing: 2
                    InkText { text: qsTr("Skin"); font.weight: Font.DemiBold; Layout.fillWidth: true }
                }
                InkButton {
                    text: qsTr("Ink")
                    prominent: app.skin === "ink"
                    onClicked: app.skin = "ink"
                }
                InkButton {
                    text: qsTr("Modern")
                    prominent: app.skin === "glass"
                    onClicked: app.skin = "glass"
                }
                InkButton {
                    text: qsTr("Glossy")
                    prominent: app.skin === "glossy"
                    onClicked: app.skin = "glossy"
                }
            }
            GridLayout {
                visible: Theme.ink
                Layout.fillWidth: true
                columns: page.compact ? 1 : 2
                columnSpacing: 16
                rowSpacing: 8
                Repeater {
                    model: [
                        { key: "primaryInk", label: qsTr("First ink splat") },
                        { key: "secondaryInk", label: qsTr("Second ink splat") },
                        { key: "highlight", label: qsTr("Button highlight") },
                        { key: "background", label: qsTr("Background") }
                    ]
                    delegate: RowLayout {
                        required property var modelData
                        readonly property color swatch: app.appearanceColors[modelData.key]
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        spacing: 8
                        Rectangle {
                            implicitWidth: 22; implicitHeight: 22; radius: 5
                            color: swatch
                            border.color: Theme.glassBorder
                        }
                        InkText { text: modelData.label; Layout.fillWidth: true }
                        InkButton {
                            text: qsTr("Change…")
                            Accessible.name: qsTr("Change %1 color").arg(modelData.label)
                            onClicked: {
                                colorPicker.colorKey = modelData.key
                                colorPicker.title = modelData.label
                                colorPicker.selectedColor = swatch
                                colorPicker.open()
                            }
                        }
                    }
                }
            }
            InkButton { visible: Theme.ink; text: qsTr("Reset colors"); onClicked: app.resetAppearance() }
        }
    }

    Repeater {
        model: app.settings.groups
        delegate: HudCard {
            id: groupCard
            required property var modelData
            visible: modelData.id !== "Controls"
            Layout.fillWidth: true
            heading: modelData.title
            tint: modelData.id === "LAN play" ? Theme.lime : Theme.magenta
            ColumnLayout {
                width: parent.width
                spacing: 6

                // Graphics quality presets bar
                Item {
                    visible: groupCard.modelData.id === "Graphics"
                    Layout.fillWidth: true
                    implicitHeight: presetRow.implicitHeight + 18
                    HudPlate { anchors.fill: parent; fill: Theme.night; cut: 7 }
                    RowLayout {
                        id: presetRow
                        anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 11; rightMargin: 11 }
                        spacing: 10
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            spacing: 2
                            InkText { text: qsTr("Graphics preset"); font.weight: Font.DemiBold; Layout.fillWidth: true }
                            InkText { text: qsTr("Applies a set of quality knobs at once."); kind: "caption"; Layout.fillWidth: true }
                        }
                        InkButton { text: qsTr("Performance"); onClicked: app.settings.applyGraphicsPreset("Performance") }
                        InkButton { text: qsTr("Balanced"); onClicked: app.settings.applyGraphicsPreset("Balanced") }
                        InkButton { text: qsTr("Quality"); onClicked: app.settings.applyGraphicsPreset("Quality") }
                    }
                }

                Repeater {
                    model: groupCard.modelData.settings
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
                            InkField {
                                visible: row.modelData.kind === "text"
                                Accessible.name: row.modelData.title
                                Layout.fillWidth: row.stacked
                                Layout.preferredWidth: 220
                                placeholderText: qsTr("Player")
                                text: row.current
                                maximumLength: 32
                                onEditingFinished: app.settings.set(row.modelData.key, text.trim())
                            }
                            InkChoice {
                                visible: row.modelData.kind === "choice" || row.modelData.kind === "adapter" || row.modelData.kind === "iconpack"
                                Accessible.name: row.modelData.title
                                Layout.fillWidth: row.stacked
                                Layout.preferredWidth: row.modelData.kind === "adapter" ? 290 : 238
                                options: row.modelData.kind === "adapter"
                                    ? (app.settings.revision >= 0 ? app.settings.adapters() : [])
                                    : row.modelData.kind === "iconpack"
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
    }

    HudCard {
        Layout.fillWidth: true
        heading: qsTr("Launcher")
        tint: Theme.orange
        ColumnLayout {
            width: parent.width
            spacing: 6
            Item {
                Layout.fillWidth: true
                implicitHeight: languageRow.implicitHeight + 18
                HudPlate { anchors.fill: parent; fill: Theme.night; cut: 7 }
                RowLayout {
                    id: languageRow
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 11; rightMargin: 11 }
                    spacing: 16
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        spacing: 2
                        InkText { text: qsTr("Different language for the launcher"); font.weight: Font.DemiBold; Layout.fillWidth: true }
                        InkText { text: qsTr("By default, the launcher follows the game's Language setting. Turn this on to pick a separate language for the launcher."); kind: "caption"; Layout.fillWidth: true }
                    }
                    InkSwitch {
                        Accessible.name: qsTr("Different language for the launcher")
                        checked: app.customLanguages
                        onToggled: app.customLanguages = checked
                    }
                }
            }
            Item {
                visible: app.customLanguages || !app.prepared
                Layout.fillWidth: true
                implicitHeight: launcherLanguageRow.implicitHeight + 18
                HudPlate { anchors.fill: parent; fill: Theme.night; cut: 7 }
                RowLayout {
                    id: launcherLanguageRow
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 11; rightMargin: 11 }
                    spacing: 16
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        spacing: 2
                        InkText { text: qsTr("Launcher language"); font.weight: Font.DemiBold; Layout.fillWidth: true }
                        InkText { text: qsTr("Applies immediately across the launcher."); kind: "caption"; Layout.fillWidth: true }
                    }
                    InkChoice {
                        Accessible.name: qsTr("Launcher language")
                        Layout.preferredWidth: 238
                        options: app.launcherLanguages
                        current: app.customLanguages ? app.launcherLanguage : app.language
                        onPicked: (value) => {
                            if (!app.customLanguages) app.customLanguages = true
                            app.launcherLanguage = value
                        }
                    }
                }
            }
            Item {
                Layout.fillWidth: true
                implicitHeight: minimizeRow.implicitHeight + 18
                HudPlate { anchors.fill: parent; fill: Theme.night; cut: 7 }
                RowLayout {
                    id: minimizeRow
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 11; rightMargin: 11 }
                    spacing: 16
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        spacing: 2
                        InkText { text: qsTr("Minimize while playing"); font.weight: Font.DemiBold; Layout.fillWidth: true }
                        InkText { text: qsTr("Minimizes the launcher window after the game opens and restores it when you exit."); kind: "caption"; Layout.fillWidth: true }
                    }
                    InkSwitch {
                        Accessible.name: qsTr("Minimize while playing")
                        checked: app.hideWhilePlaying
                        onToggled: app.hideWhilePlaying = checked
                    }
                }
            }
            Item {
                visible: tray.available
                Layout.fillWidth: true
                implicitHeight: trayRow.implicitHeight + 18
                HudPlate { anchors.fill: parent; fill: Theme.night; cut: 7 }
                RowLayout {
                    id: trayRow
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 11; rightMargin: 11 }
                    spacing: 16
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        spacing: 2
                        InkText { text: qsTr("Keep running in the tray"); font.weight: Font.DemiBold; Layout.fillWidth: true }
                        InkText { text: qsTr("Closing the window hides inkypaint in the system tray, and minimizing while playing takes it off the taskbar. Quit from the tray icon."); kind: "caption"; Layout.fillWidth: true }
                    }
                    InkSwitch {
                        Accessible.name: qsTr("Keep running in the tray")
                        checked: tray.closeToTray
                        onToggled: tray.closeToTray = checked
                    }
                }
            }
            Item {
                Layout.fillWidth: true
                implicitHeight: discordRow.implicitHeight + 18
                HudPlate { anchors.fill: parent; fill: Theme.night; cut: 7 }
                RowLayout {
                    id: discordRow
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 11; rightMargin: 11 }
                    spacing: 16
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        spacing: 2
                        InkText { text: qsTr("Discord rich presence"); font.weight: Font.DemiBold; Layout.fillWidth: true }
                        InkText { text: qsTr("Shows your friends on Discord what you are playing."); kind: "caption"; Layout.fillWidth: true }
                    }
                    InkSwitch {
                        Accessible.name: qsTr("Discord rich presence")
                        checked: app.discordPresence
                        onToggled: app.discordPresence = checked
                    }
                }
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        InkText { text: qsTr("Settings take effect on the next game launch."); kind: "caption"; Layout.fillWidth: true }
        InkButton { text: qsTr("Reset to Defaults…"); onClicked: confirmReset.open() }
    }
    Dialog {
        id: confirmReset
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Reset all game settings to their defaults?")
        standardButtons: Dialog.Reset | Dialog.Cancel
        palette.window: Theme.panel
        palette.windowText: Theme.text
        palette.button: Theme.panelRaised
        palette.buttonText: Theme.text
        background: HudPlate { cut: 16 }
        onReset: { app.settings.resetAll(); close() }
    }
}
