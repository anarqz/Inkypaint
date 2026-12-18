// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls.Basic
import QtQuick.Dialogs

Item {
    id: page
    FolderDialog {
        options: FolderDialog.DontUseNativeDialog
        acceptLabel: qsTr("Open")
        rejectLabel: qsTr("Cancel")
        id: steamFolder
        title: qsTr("Choose Steam/userdata/<account number>")
        onAccepted: steamAccount.current = selectedFolder.toString()
    }
    FileDialog {
        options: FileDialog.DontUseNativeDialog
        acceptLabel: qsTr("Open")
        rejectLabel: qsTr("Cancel")
        id: artFile
        title: qsTr("Choose game artwork")
        nameFilters: [qsTr("Images (*.png *.jpg *.jpeg *.webp)")]
        onAccepted: shortcuts.chooseArtwork(selectedFile)
    }
    Popup {
        id: shortcutPopup
        anchors.centerIn: Overlay.overlay
        width: Math.min(520, page.width - 24)
        modal: true
        focus: true
        padding: 24
        background: Rectangle { radius: 20; color: Theme.dusk; border.color: Theme.glassBorder }
        onOpened: { shortcuts.refreshAccounts(); desktopShortcut.forceActiveFocus() }
        contentItem: ColumnLayout {
            spacing: 14
            InkText { text: qsTr("Direct game shortcuts"); kind: "title"; Layout.fillWidth: true }
            InkText { text: qsTr("Start this game with your saved settings and LinkSol sign-in, without opening the launcher."); Layout.fillWidth: true }
            InkButton { id: desktopShortcut; text: qsTr("Create desktop shortcut"); enabled: !shortcuts.busy; onClicked: shortcuts.desktop() }
            InkText { text: qsTr("Exit Steam completely before adding a game. Choose the Steam account to add it to."); kind: "secondary"; Layout.fillWidth: true }
            InkChoice {
                id: steamAccount
                options: shortcuts.accounts
                current: shortcuts.accounts.length === 1 ? shortcuts.accounts[0].value : ""
                onPicked: value => current = value
                Layout.fillWidth: true
            }
            RowLayout {
                InkButton { text: qsTr("Choose account folder…"); enabled: !shortcuts.busy; onClicked: steamFolder.open() }
                InkButton { text: qsTr("Add to Steam"); enabled: !shortcuts.busy; onClicked: shortcuts.steam(steamAccount.current) }
            }
            InkText { text: qsTr("Artwork comes from Wikipedia/Wikimedia, bundled branding, or an image you choose."); kind: "secondary"; Layout.fillWidth: true }
            InkButton { text: qsTr("Choose artwork…"); enabled: !shortcuts.busy; onClicked: artFile.open() }
            InkText { text: shortcuts.status; visible: text.length > 0; Layout.fillWidth: true }
            InkButton { text: qsTr("Done"); onClicked: shortcutPopup.close() }
        }
    }

    PageScroll {
        anchors.fill: parent

        // A build LinkSol does not support: it starts offline (AppModel::unsupportedBuild)
        Banner {
            visible: app.unsupportedBuild !== ""
            text: app.unsupportedBuild
            Layout.fillWidth: true
            Layout.topMargin: 12
        }

        GridLayout {
            id: dashboard
            Layout.fillWidth: true
            Layout.topMargin: 12
            columns: width >= 630 ? 2 : 1
            columnSpacing: 14
            rowSpacing: 14

            Item {
                id: hero
                Layout.fillWidth: true
                Layout.fillHeight: true
                implicitHeight: heroContent.implicitHeight + 42

                HudPlate {
                    anchors.fill: parent
                    fill: "#251e2e"
                    edge: "#654354"
                    cut: 22
                }

                Item {
                    anchors.fill: parent
                    anchors.margins: 12
                    clip: true
                    SplatMark {
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.rightMargin: -50
                        anchors.topMargin: -64
                        splat: "burst"
                        color: Qt.rgba(0.83, 0.23, 0.52, 0.27)
                        size: Math.min(parent.width * 0.8, 290)
                        angle: 18
                    }
                    SplatMark {
                        anchors.left: parent.left
                        anchors.bottom: parent.bottom
                        anchors.leftMargin: -38
                        anchors.bottomMargin: -30
                        splat: "streak"
                        color: Qt.rgba(0.54, 0.34, 0.97, 0.22)
                        size: 190
                        angle: 16
                    }
                }

                ColumnLayout {
                    id: heroContent
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 20; rightMargin: 20 }
                    spacing: 18

                    Image {
                        id: gameLogo
                        visible: status !== Image.Error
                        source: app.logo.toString() !== "" ? app.logo : "qrc:/inkypaint/assets/splatoon3-fan-logo.png"
                        fillMode: Image.PreserveAspectFit
                        Layout.alignment: Qt.AlignHCenter
                        Layout.fillWidth: true
                        Layout.preferredWidth: 382
                        Layout.maximumWidth: 382
                        Layout.preferredHeight: dashboard.columns === 1 ? 170 : 214
                        mipmap: true
                        Accessible.role: Accessible.Graphic
                        Accessible.name: app.gameName
                    }
                    InkText {
                        visible: !gameLogo.visible
                        text: app.gameName
                        kind: "ink"
                        inkSize: 42
                        horizontalAlignment: Text.AlignHCenter
                        Layout.fillWidth: true
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        InkButton {
                            id: launchButton
                            visible: !app.playing && !app.launching
                            Layout.fillWidth: true
                            Layout.preferredHeight: 59
                            large: true
                            prominent: true
                            text: app.prepared ? qsTr("Play") : qsTr("Set Up %1").arg(app.gameName)
                            iconName: app.prepared ? "play" : "files"
                            font.family: Theme.displayFamily
                            font.pixelSize: app.prepared ? 28 : 20
                            leftPadding: 19
                            rightPadding: 12
                            scale: down ? 0.98 : 1
                            Behavior on scale { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                            background: HudPlate {
                                cut: 16
                                edge: launchButton.activeFocus ? Theme.lime : Qt.lighter(launchButton.tint, 1.35)
                                fill: launchButton.actionFill
                                Behavior on fill { ColorAnimation { duration: 130; easing.type: Easing.OutCubic } }
                            }
                            onClicked: {
                                if (app.prepared) app.play()
                                else app.pane = "files"
                            }
                        }
                        InkButton {
                            visible: app.playing
                            Layout.fillWidth: true
                            large: true
                            destructive: true
                            text: qsTr("Quit Game")
                            onClicked: app.stop()
                        }
                        InkButton {
                            id: settingsButton
                            visible: app.prepared && !app.playing
                            Layout.preferredHeight: 59
                            Layout.preferredWidth: dashboard.columns === 1 && dashboard.width < 445 ? 57 : implicitWidth
                            large: true
                            onInk: true
                            text: dashboard.columns === 1 && dashboard.width < 445 ? "" : qsTr("Settings")
                            iconName: "settings"
                            Accessible.name: qsTr("Settings")
                            leftPadding: 16
                            rightPadding: 16
                            background: HudPlate {
                                cut: 12
                                edge: settingsButton.activeFocus ? Theme.lime : Theme.rim
                                fill: settingsButton.hovered ? "#51405d" : Theme.panelRaised
                                Behavior on fill { ColorAnimation { duration: 130 } }
                            }
                            onClicked: app.pane = "settings"
                        }
                    }
                }
            }

            Item {
                Layout.fillWidth: dashboard.columns === 1
                Layout.fillHeight: app.prepared
                Layout.alignment: Qt.AlignTop
                Layout.preferredWidth: 248
                implicitHeight: statusContent.implicitHeight + 30

                HudPlate { anchors.fill: parent; fill: "#211b29"; cut: 17 }

                ColumnLayout {
                    id: statusContent
                    anchors { left: parent.left; right: parent.right; top: parent.top; margins: 15 }
                    spacing: 9

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Rectangle {
                            width: 8
                            height: 8
                            radius: width / 2
                            color: app.prepared ? Theme.lime : Theme.orange
                        }
                        InkText {
                            text: app.statusLine
                            kind: "ink"
                            inkSize: 18
                            Layout.fillWidth: true
                        }
                    }
                    Repeater {
                        model: [
                            { title: qsTr("Version"), value: app.gameVersion },
                            { title: qsTr("Runtime"), value: app.prepared ? "nxnative Vulkan" : "" },
                            { title: qsTr("Frame rate"), value: app.prepared && app.settings.revision >= 0 ? app.settings.label(qsTr("fps_limit")) : "" },
                            { title: qsTr("Mode"), value: app.prepared && app.settings.revision >= 0 ? app.settings.label(qsTr("operation_mode")) : "" },
                            { title: qsTr("Online"), value: !app.prepared ? "" : app.online.playsOnline && app.unsupportedBuild === "" ? "LinkSol" : qsTr("Offline") }
                        ]
                        delegate: Item {
                            required property var modelData
                            visible: modelData.value !== ""
                            Layout.fillWidth: true
                            implicitHeight: statLine.implicitHeight + 16

                            HudPlate { anchors.fill: parent; cut: 7; fill: "#15121d"; edge: "#43364f" }
                            RowLayout {
                                id: statLine
                                anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 11; rightMargin: 11 }
                                spacing: 8
                                InkText { text: modelData.title; kind: "caption"; Layout.fillWidth: true }
                                InkText { text: modelData.value; font.weight: Font.Bold; horizontalAlignment: Text.AlignRight }
                            }
                        }
                    }
                }
            }
        }

        Banner {
            visible: app.lastExit !== ""
            text: app.lastExit
            Layout.fillWidth: true
        }

        InkText {
            visible: app.saveNote.length > 0
            text: app.saveNote
            kind: "caption"
            color: Theme.orange
            Layout.fillWidth: true
        }

        Item {
            Layout.fillWidth: true
            implicitHeight: utilityContent.implicitHeight + 24
            HudPlate { anchors.fill: parent; fill: "#201a28"; cut: 15 }

            ColumnLayout {
                id: utilityContent
                anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 14; rightMargin: 14 }
                spacing: 10
                Flow {
                    visible: app.prepared
                    Layout.fillWidth: true
                    spacing: 8
                    InkButton { text: qsTr("Show Game Folder"); onClicked: app.revealGameFolder() }
                    InkButton { text: qsTr("Show Save Location"); onClicked: app.revealSaveLocation() }
                    InkButton { text: qsTr("Game shortcuts…"); onClicked: shortcutPopup.open() }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    InkSwitch { checked: app.hideWhilePlaying; onToggled: app.hideWhilePlaying = checked }
                    InkText {
                        text: qsTr("Minimize the launcher while playing")
                        kind: "secondary"
                        Layout.fillWidth: true
                    }
                }
            }
        }
    }
}
