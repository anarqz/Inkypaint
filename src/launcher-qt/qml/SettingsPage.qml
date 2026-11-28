// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

PageScroll {
    id: page
    cornerInk: Theme.magenta
    Hero {
        title: "Settings"
        subtitle: "Player profile, launch options, and launcher preferences."
        glyph: "⚙"
        ink: Theme.magenta
        angle: 14
    }
    Banner { visible: app.settings.error !== ""; text: app.settings.error; Layout.fillWidth: true }

    Repeater {
        model: app.settings.groups
        delegate: GlassCard {
            required property var modelData
            Layout.fillWidth: true
            ColumnLayout {
                width: parent.width
                spacing: 16
                InkText { text: modelData.title; kind: "title" }
                Repeater {
                    model: modelData.settings
                    delegate: RowLayout {
                        id: row
                        required property var modelData
                        readonly property string current: app.settings.revision >= 0 ? app.settings.value(modelData.key) : ""
                        Layout.fillWidth: true
                        spacing: 16
                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            spacing: 2
                            InkText { text: row.modelData.title; font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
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
                            placeholderText: "Player"
                            text: row.current
                            maximumLength: 32
                            onEditingFinished: app.settings.set(row.modelData.key, text.trim())
                        }
                        InkChoice {
                            visible: row.modelData.kind === "choice"
                            options: row.modelData.options
                            current: row.current
                            onPicked: (value) => app.settings.set(row.modelData.key, value)
                        }
                    }
                }
            }
        }
    }

    GlassCard {
        Layout.fillWidth: true
        ColumnLayout {
            width: parent.width
            spacing: 16
            InkText { text: "Launcher"; kind: "title" }
            RowLayout {
                Layout.fillWidth: true
                spacing: 16
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    spacing: 2
                    InkText { text: "Minimize while playing"; font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                    InkText { text: "Minimizes the launcher window after the game opens and restores it when you exit."; kind: "caption"; Layout.fillWidth: true }
                }
                InkSwitch {
                    checked: app.hideWhilePlaying
                    onToggled: app.hideWhilePlaying = checked
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 16
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    spacing: 2
                    InkText { text: "Discord rich presence"; font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                    InkText { text: "Shows your friends on Discord what you are playing."; kind: "caption"; Layout.fillWidth: true }
                }
                InkSwitch {
                    checked: app.discordPresence
                    onToggled: app.discordPresence = checked
                }
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        InkText { text: "Settings take effect on the next game launch."; kind: "caption"; Layout.fillWidth: true }
        InkButton { text: "Reset to Defaults…"; onClicked: confirmReset.open() }
    }
    Dialog {
        id: confirmReset
        anchors.centerIn: Overlay.overlay
        modal: true
        title: "Reset all game settings to their defaults?"
        standardButtons: Dialog.Reset | Dialog.Cancel
        onReset: { app.settings.resetAll(); close() }
    }
}
