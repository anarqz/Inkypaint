// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// The game's settings file, recompiled/0100C2500FC20000/0100C2500FC20000.ini in the data folder
PageScroll {
    id: page
    property string inputPage: ""
    cornerInk: Theme.magenta
    Hero {
        title: page.inputPage === "keyboard" ? qsTr("Keyboard input") : page.inputPage === "controller" ? qsTr("Controller input") : qsTr("Settings")
        subtitle: app.prepared || app.settings.exists ? qsTr("Saved in the game's settings file as you change them.")
                                                       : qsTr("Settings belong to the prepared game: set it up in Game Files first.")
        glyph: "⚙"
        ink: Theme.magenta
        angle: 14
    }
    Banner { visible: app.settings.error !== ""; text: app.settings.error; Layout.fillWidth: true }

    InkButton { visible: page.inputPage !== ""; text: qsTr("Back to Settings"); onClicked: app.pane = "settings" }
    Banner {
        visible: page.inputPage === "controller"
        Layout.fillWidth: true
        text: qsTr("Start the game through Steam to use Steam Input layouts. For native gyro, use a controller that exposes motion sensors to SDL. If Steam presents it as a virtual Xbox controller without gyro, disable Steam Input for this game's shortcut, or use Steam's gyro-to-mouse layout with mouse aiming enabled. Handheld sensor access depends on the system's drivers.")
    }
    Repeater {
        model: app.settings.groups.filter(g => page.inputPage === "keyboard" ? ["Keyboard and mouse", "Keys in menus"].includes(g.title) : page.inputPage === "controller" ? g.title === "Controller input" : !["Keyboard and mouse", "Keys in menus", "Controller input"].includes(g.title))
        delegate: GlassCard {
            required property var modelData
            objectName: modelData.title
            Layout.fillWidth: true
            id: card
            // the settings belong to the prepared game, but the language is there before setup: a player picks the
            // launcher's language for the setup screens too (the game's file is made with the first change)
            readonly property bool ready: app.prepared || app.settings.exists
            ColumnLayout {
                width: parent.width
                spacing: 16
                InkText { text: qsTr(modelData.title); kind: "title" }
                Flow {
                    visible: modelData.title === "Graphics"
                    enabled: card.ready
                    opacity: enabled ? 1 : 0.5
                    Layout.fillWidth: true
                    spacing: 10
                    Repeater {
                        model: [QT_TR_NOOP("Performance"), QT_TR_NOOP("Balanced"), QT_TR_NOOP("Quality")]
                        delegate: InkButton {
                            required property string modelData
                            text: qsTr(modelData)
                            onClicked: app.settings.applyGraphicsPreset(modelData)
                        }
                    }
                }
                InkText {
                    visible: modelData.title === "Graphics"
                    text: qsTr("Settings marked next launch need a restart. Change individual settings below.")
                    kind: "caption"
                    Layout.fillWidth: true
                }
                RowLayout {
                    visible: modelData.title === "Controls"
                    enabled: card.ready
                    opacity: enabled ? 1 : 0.5
                    InkButton { text: qsTr("Change keyboard input"); onClicked: app.pane = "keyboardInput" }
                    InkButton { text: qsTr("Change controller input"); onClicked: app.pane = "controllerInput" }
                }
                Repeater {
                    model: modelData.settings
                    delegate: RowLayout {
                        id: row
                        required property var modelData
                        readonly property string current: app.settings.revision >= 0 ? app.settings.value(modelData.key) : ""
                        // the language row is the launcher's too, unless the launcher has a language of its own
                        readonly property string shownTitle: modelData.key === "language" && app.customLanguages ? qsTr("Game language") : qsTr(modelData.title)
                        readonly property string shownDetail: modelData.key === "language" && app.customLanguages ? "" : qsTr(modelData.detail)
                        Layout.fillWidth: true
                        spacing: 16
                        enabled: card.ready || modelData.key === "language"
                        opacity: enabled ? 1 : 0.5
                        ColumnLayout {
                            // the room the control leaves: its preferred width 0, so a long detail wraps instead
                            // of running under the control, and a row without one still pushes it to the right
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            spacing: 2
                            RowLayout {
                                spacing: 8
                                Layout.fillWidth: true
                                InkText { text: row.shownTitle; font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                                Rectangle {
                                    visible: row.modelData.nextLaunch
                                    radius: 8
                                    color: Qt.rgba(1, 1, 1, 0.1)
                                    implicitWidth: nl.implicitWidth + 12
                                    implicitHeight: nl.implicitHeight + 2
                                    InkText { id: nl; anchors.centerIn: parent; text: qsTr("next launch"); kind: "caption"; font.pixelSize: 10; font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                                }
                                Item { Layout.fillWidth: true }
                            }
                            InkText { visible: row.shownDetail !== ""; text: row.shownDetail; kind: "caption"; Layout.fillWidth: true }
                        }
                        Loader { active: row.modelData.kind === "controller_map"; visible: active; Layout.preferredWidth: 320; sourceComponent: Component { ControllerMap {} } }
                        InkSwitch {
                            Accessible.name: row.shownTitle
                            visible: row.modelData.kind === "toggle"
                            checked: row.current !== "0"
                            onToggled: app.settings.set(row.modelData.key, checked ? "1" : "0")
                        }
                        KeyCapture {
                            visible: row.modelData.kind === "key"
                            Layout.fillWidth: false
                            current: row.current
                            fallback: row.modelData.fallback || ""
                            onPicked: (value) => app.settings.set(row.modelData.key, value)
                        }
                        InkField {
                            visible: row.modelData.kind === "text"
                            Accessible.name: row.shownTitle
                            placeholderText: qsTr("Use profile name")
                            text: row.current
                            maximumLength: 32
                            onEditingFinished: app.settings.set(row.modelData.key, text.trim())
                        }
                        InkChoice {
                            objectName: row.modelData.key + "Choice"
                            enabled: row.modelData.key !== "fps_limit" || (app.settings.revision >= 0 && app.settings.value("smooth_motion") !== "0")
                            opacity: enabled ? 1 : 0.45
                            visible: row.modelData.kind !== "toggle" && row.modelData.kind !== "key" && row.modelData.kind !== "controller_map" && row.modelData.kind !== "text"
                            options: row.modelData.kind === "adapter" ? (app.settings.revision >= 0 ? app.settings.adapters() : []) : row.modelData.options
                            current: row.current
                            onPicked: (value) => app.settings.set(row.modelData.key, value)
                        }
                    }
                }
                // under the language row: the launcher's own language settings, applied at once (no next launch)
                RowLayout {
                    visible: modelData.title === "Display"
                    Layout.fillWidth: true
                    spacing: 16
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        spacing: 2
                        InkText { text: qsTr("Separate launcher and game languages"); font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                        InkText { text: qsTr("Off: the launcher uses the game language."); kind: "caption"; Layout.fillWidth: true }
                    }
                    InkSwitch {
                        objectName: "customLanguagesSwitch"
                        Accessible.name: qsTr("Separate launcher and game languages")
                        checked: app.customLanguages
                        onToggled: app.customLanguages = checked
                    }
                }
                RowLayout {
                    visible: modelData.title === "Display" && app.customLanguages
                    Layout.fillWidth: true
                    spacing: 16
                    InkText { text: qsTr("Launcher language"); font.weight: Font.DemiBold; wrapMode: Text.NoWrap; Layout.fillWidth: true }
                    InkChoice {
                        objectName: "launcherLanguageChoice"
                        Accessible.name: qsTr("Launcher language")
                        options: app.launcherLanguages
                        current: app.launcherLanguage
                        onPicked: (value) => app.launcherLanguage = value
                    }
                }
            }
        }
    }

    GlassCard { // the launcher's own, kept by the launcher and not in the game's settings file
        objectName: "Launcher"
        visible: page.inputPage === ""
        Layout.fillWidth: true
        ColumnLayout {
            width: parent.width
            spacing: 16
            InkText { text: qsTr("Launcher"); kind: "title" }
            RowLayout {
                Layout.fillWidth: true
                spacing: 16
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    spacing: 2
                    InkText { text: qsTr("Discord rich presence"); font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                    InkText { text: qsTr("Shows your friends on Discord what you are playing, from the launcher's page to the stage of your battle."); kind: "caption"; Layout.fillWidth: true }
                }
                InkSwitch {
                    Accessible.name: qsTr("Discord rich presence")
                    checked: app.discordPresence
                    onToggled: app.discordPresence = checked
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 16
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    spacing: 2
                    InkText { text: qsTr("Check for updates"); font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                    InkText { text: qsTr("Asks the project's server for a newer inkypaint when the launcher starts, and offers it in a banner. Nothing is installed without your click."); kind: "caption"; Layout.fillWidth: true }
                }
                InkSwitch {
                    Accessible.name: qsTr("Check for updates")
                    checked: updater.enabled
                    onToggled: updater.enabled = checked
                }
            }
        }
    }
    RowLayout {
        Layout.fillWidth: true
        InkText { text: qsTr("The game reads them when it starts, except where they say otherwise."); kind: "caption"; Layout.fillWidth: true }
        InkButton { text: qsTr("Reset to Defaults…"); enabled: app.settings.exists; onClicked: confirmReset.open() }
    }
    Dialog {
        id: confirmReset
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Reset all game settings to their defaults?")

        standardButtons: Dialog.Reset | Dialog.Cancel
        onReset: { app.settings.resetAll(); close() }
    }
}
