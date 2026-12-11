// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls.Basic
import QtQuick.Dialogs

Item {
    id: page
    FolderDialog {
        id: steamFolder
        title: qsTr("Choose Steam/userdata/<account number>")
        onAccepted: steamAccount.current = selectedFolder.toString()
    }
    FileDialog {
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
    // the ink backdrop is Main's, behind the update banner too: the banner sits on the ink as the page's buttons do

    // the game's folder and its saves, bottom right, on the line of the page's last row; one over the other when the
    // window is narrow
    Column {
        anchors { right: parent.right; bottom: parent.bottom; margins: 36 }
        spacing: 10
        Rectangle { // the note on a dark backing, so it reads on the splats as the buttons do
            visible: app.saveNote.length > 0
            anchors.right: parent.right
            width: note.implicitWidth + 24
            height: note.implicitHeight + 14
            radius: 12
            color: Qt.rgba(Theme.night.r, Theme.night.g, Theme.night.b, 0.82)
            InkText {
                id: note
                anchors.centerIn: parent
                width: Math.min(implicitWidth, 360, page.width - 96)
                horizontalAlignment: Text.AlignRight
                wrapMode: Text.WordWrap
                kind: "caption"
                color: Theme.orange
                text: app.saveNote
            }
        }
        Grid {
            anchors.right: parent.right
            columns: page.width < 820 ? 1 : 2
            spacing: 10
            horizontalItemAlignment: Grid.AlignRight
            InkButton {
                text: qsTr("Show Game Folder")
                iconText: "📁"
                onInk: true
                enabled: app.prepared
                onClicked: app.revealGameFolder()
            }
            InkButton {
                text: qsTr("Show Save Location")
                iconText: "💾"
                onInk: true
                enabled: app.prepared
                onClicked: app.revealSaveLocation()
            }
        }
    }

    ColumnLayout {
        anchors { left: parent.left; bottom: parent.bottom; margins: 36 }
        width: Math.min(620, parent.width - 72)
        spacing: 18

        Rectangle { // the version and the state
            radius: height / 2
            color: Qt.rgba(1, 1, 1, 0.1)
            border.color: Theme.glassBorder
            implicitWidth: status.implicitWidth + 24
            implicitHeight: status.implicitHeight + 12
            InkText {
                id: status
                anchors.centerIn: parent
                text: qsTr("<b>VERSION %1</b>  ·  %2").arg(app.gameVersion).arg(app.statusLine)
                textFormat: Text.StyledText
                kind: "caption"
                color: Qt.rgba(1, 1, 1, 0.9)
                wrapMode: Text.NoWrap
            }
        }

        Image { // the game's logo, when the launcher was packaged with one
            visible: app.logo.toString() !== ""
            source: app.logo
            fillMode: Image.PreserveAspectFit
            Layout.maximumWidth: 440
            Layout.preferredWidth: 440
            Layout.preferredHeight: visible ? implicitHeight * 440 / Math.max(1, implicitWidth) : 0
            Layout.leftMargin: -12
            smooth: true
            mipmap: true
        }
        Text { // else its name in type
            visible: app.logo.toString() === ""
            text: app.gameName
            color: "white"
            font.family: Theme.family
            font.pixelSize: 68
            font.weight: Font.Black
            font.italic: true
            rotation: -3
            transformOrigin: Item.Left
            style: Text.Raised
            styleColor: Theme.purple
        }

        Row {
            spacing: 12
            InkButton {
                visible: !app.prepared
                prominent: true
                large: true
                tint: Theme.purple
                text: qsTr("Set Up %1").arg(app.gameName)

                iconText: "⬇"
                onClicked: app.pane = "files"
            }
            Rectangle {
                visible: app.prepared && app.playing
                radius: height / 2
                color: Qt.rgba(0.80, 0.95, 0.20, 0.3)
                border.color: Qt.rgba(0.80, 0.95, 0.20, 0.6)
                implicitWidth: playingLabel.implicitWidth + 44
                implicitHeight: 48
                InkText { id: playingLabel; anchors.centerIn: parent; text: qsTr("🎮  Playing"); kind: "title"; wrapMode: Text.NoWrap }
            }
            InkButton {
                visible: app.prepared && app.playing
                large: true
                destructive: true
                text: qsTr("Quit Game")
                iconText: "■"
                onClicked: app.stop()
            }
            Item {
                visible: app.prepared && !app.playing
                implicitWidth: playButton.implicitWidth
                implicitHeight: playButton.implicitHeight
                SplatMark { // the burst of ink when the game starts
                    id: burst
                    anchors.centerIn: parent
                    splat: "burst"
                    color: Theme.lime
                    size: 420
                    scale: 0.1
                    opacity: 0
                    ParallelAnimation {
                        id: burstAnim
                        NumberAnimation { target: burst; property: "scale"; from: 0.1; to: 1; duration: 450; easing.type: Easing.OutBack }
                        SequentialAnimation {
                            PropertyAction { target: burst; property: "opacity"; value: 1 }
                            PauseAnimation { duration: 350 }
                            NumberAnimation { target: burst; property: "opacity"; to: 0; duration: 900; easing.type: Easing.OutCubic }
                        }
                    }
                }
                InkButton {
                    id: playButton
                    prominent: true
                    large: true
                    tint: Theme.lime
                    text: qsTr("Play")
                    iconText: "▶"
                    font.pixelSize: 22
                    font.weight: Font.Black
                    onClicked: { burst.angle = Math.random() * 360; burstAnim.restart(); app.play() }
                }
            }
            InkButton {
                visible: app.prepared && !app.playing
                large: true
                text: "⚙"
                onClicked: app.pane = "settings"
            }
        }

        ColumnLayout {
            visible: app.recompileReason.length > 0
            Layout.fillWidth: true

            InkText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: app.recompileReason
            }
            InkButton {
                text: qsTr("Recompile game")
                enabled: !app.playing && !app.preparer.running
                onClicked: app.askRecompile()
            }
        }

        Flow { // the settings that matter most, at a glance
            visible: app.prepared
            Layout.fillWidth: true
            spacing: 10
            Repeater {
                model: [
                    { title: QT_TR_NOOP("Resolution"), value: app.settings.revision >= 0 ? app.settings.label("resolution") : "" },
                    { title: QT_TR_NOOP("Frame rate"), value: app.settings.revision >= 0 ? app.settings.label("fps_limit") : "" },
                    { title: QT_TR_NOOP("Shaders"), value: app.settings.revision >= 0 && app.settings.value("async_pipelines") !== "0" ? qsTr("In the background") : qsTr("Waited for") },
                    { title: QT_TR_NOOP("Online"), value: app.online.playsOnline ? "LinkSol" : qsTr("Offline") }
                ]
                delegate: Rectangle {
                    required property var modelData
                    radius: 16
                    color: Qt.rgba(1, 1, 1, 0.08)
                    border.color: Theme.glassBorder
                    implicitWidth: Math.max(140, tileCol.implicitWidth + 28)
                    implicitHeight: tileCol.implicitHeight + 20
                    Column {
                        id: tileCol
                        anchors { left: parent.left; verticalCenter: parent.verticalCenter; leftMargin: 14 }
                        spacing: 4
                        InkText { text: qsTr(modelData.title); kind: "caption"; font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                        InkText { text: qsTr(modelData.value); font.weight: Font.Bold; wrapMode: Text.NoWrap }
                    }
                }
            }
        }

        Banner {
            visible: app.lastExit !== ""
            text: app.lastExit
            Layout.fillWidth: true
        }

        Row {
            spacing: 10
            InkSwitch { checked: app.hideWhilePlaying; onToggled: app.hideWhilePlaying = checked }
            InkText { text: qsTr("Minimize the launcher while playing"); kind: "secondary"; anchors.verticalCenter: parent.verticalCenter; wrapMode: Text.NoWrap }
        }
        InkButton {
            text: qsTr("Game shortcuts…")
            visible: app.prepared
            onClicked: shortcutPopup.open()
        }
    }
}
