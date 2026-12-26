// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Online play on LinkSol: signing in, the patches the game needs for it, and the account's friends and requests
PageScroll {
    id: page
    readonly property var online: app.online
    readonly property var patches: online.patches
    property bool switchingAccount: false

    // while the page shows: the friends every 30 seconds, and the patches once
    readonly property bool showing: app.pane === "online"
    onShowingChanged: if (showing) page.visit()
    function visit() {
        if (!online.signedIn) return
        if (app.prepared && patches.status === "unknown") app.updatePatches()
        online.refreshIfStale(25)
    }
    Timer { interval: 30000; repeat: true; running: page.showing && online.signedIn; onTriggered: online.refresh() }

    Hero {
        title: online.signedIn ? qsTr("Online on LinkSol") : qsTr("Play online")
        subtitle: qsTr("Manage your LinkSol account, friends, and game patches.")
        iconName: "online"
        ink: Theme.magenta
        angle: 16
    }
    Banner { visible: online.error !== ""; text: online.error; Layout.fillWidth: true }
    Banner { visible: app.unsupportedBuild !== ""; text: app.unsupportedBuild; Layout.fillWidth: true }
    Banner {
        visible: online.notice !== ""
        text: online.notice
        glyph: "✔"
        tint: Theme.lime
        dismissable: true
        onDismissed: online.dismissNotice()
        Layout.fillWidth: true
    }

    // ---- signing in
    Connections {
        target: online
        function onChanged() {
            if (!online.signedIn) return
            if (page.showing && app.prepared && patches.status === "unknown") app.updatePatches()
        }
        function onRequestSent() { codeField.text = "" }
        function onSignedInSuccessfully() { page.switchingAccount = false }
    }

    GridLayout {
        id: accountGrid
        Layout.fillWidth: true
        columns: width >= 720 ? 2 : 1
        columnSpacing: 14
        rowSpacing: 14

        SignInCard {
            visible: page.switchingAccount || !online.signedIn
            switching: page.switchingAccount
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            onCancelled: page.switchingAccount = false
        }

        // ---- the account
        HudCard {
            visible: online.signedIn && !page.switchingAccount
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            tint: Theme.magenta
            ColumnLayout {
                width: parent.width
                spacing: 16
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 14
                    Avatar { name: online.me.nickname || online.username; pid: online.me.id || online.username; size: 56 }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 3
                        InkText { text: online.me.nickname || online.username; kind: "ink"; inkSize: 22; Layout.fillWidth: true }
                        InkText { text: "@" + online.username; kind: "secondary"; Layout.fillWidth: true }
                    }
                    InkButton {
                        id: codeButton
                        visible: (online.me.friendCode || "") !== ""
                        property bool copied: false
                        text: copied ? qsTr("Copied") : online.me.friendCode || ""
                        iconText: copied ? "✔" : "⧉"
                        font.family: Theme.mono
                        onClicked: { online.copy(online.me.friendCode); copied = true; copyTimer.restart() }
                        Timer { id: copyTimer; interval: 1500; onTriggered: codeButton.copied = false }
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Copy your friend code")
                    }
                }
                Rectangle { Layout.fillWidth: true; height: 1; color: Theme.glassBorder }
                GridLayout {
                    Layout.fillWidth: true
                    columns: page.compact ? 1 : 3
                    columnSpacing: 12
                    rowSpacing: 8
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        InkText { text: qsTr("Play online"); kind: "headline" }
                        InkText { text: qsTr("The game signs in to LinkSol as you when it starts. Off, it plays offline."); kind: "caption"; Layout.fillWidth: true }
                    }
                    InkSwitch {
                        Accessible.name: qsTr("Play online")
                        checked: online.playsOnline
                        enabled: !app.playing
                        onToggled: online.setPlaysOnline(checked)
                    }
                    RowLayout {
                        InkButton {
                            text: qsTr("Switch Account")
                            enabled: !app.playing && !app.launching
                            onClicked: page.switchingAccount = true
                        }
                        InkButton { text: qsTr("Sign Out"); destructive: true; enabled: !app.playing && !app.launching; onClicked: online.signOut() }
                    }
                }
                InkText { visible: app.playing; text: qsTr("Changes here apply the next time the game starts."); kind: "caption" }
            }
        }

        // ---- a LinkSol dev server on this computer, for testing fests and saves
        HudCard {
            Layout.fillWidth: accountGrid.columns === 1
            Layout.preferredWidth: 282
            Layout.alignment: Qt.AlignTop
            heading: qsTr("Dev server")
            ColumnLayout {
                width: parent.width
                spacing: 12
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 16
                    InkText { text: qsTr("Use local LinkSol server"); Layout.fillWidth: true }
                    InkSwitch {
                        Accessible.name: qsTr("Use local LinkSol server")
                        checked: online.devServer
                        enabled: !app.playing && (checked || caField.text.trim() !== "")
                        onToggled: online.setDevServer(checked, caField.text)
                    }
                }
                InkText {
                    text: qsTr("The local server uses a separate account and a maxed-out cloud save for testing.")
                    kind: "caption"
                    Layout.fillWidth: true
                }
                InkField {
                    id: caField
                    mono: true
                    Accessible.name: qsTr("Dev server CA file")
                    Layout.fillWidth: true
                    enabled: !app.playing
                    text: online.devCaFile
                    placeholderText: qsTr("Dev server CA file")
                    onEditingFinished: if (online.devServer) online.setDevServer(true, text)
                }
            }
        }
    }

    // ---- the patches LinkSol needs in the game's code, and the recompile that puts them there
    HudCard {
        id: patchCard
        visible: online.signedIn && app.prepared
        readonly property bool recompile: patches.status !== "checking" && app.patchesNeedRecompile
        Layout.fillWidth: true
        heading: qsTr("Game patches")
        tint: patches.status === "failed" || recompile ? Theme.warning : Theme.purple
        GridLayout {
            width: parent.width
            columns: page.compact ? 1 : 2
            columnSpacing: 14
            rowSpacing: 8
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3
                InkText {
                    kind: "secondary"
                    Layout.fillWidth: true
                    text: app.preparer.running ? qsTr("Recompiling with the patches…")
                        : patches.status === "unknown" ? qsTr("LinkSol patches the game's online client. Checking for them…")
                        : patches.status === "checking" ? qsTr("Checking LinkSol's newest patches…")
                        : patches.status === "failed" ? patches.failure
                        : patchCard.recompile ? qsTr("Downloaded (%1). The game needs a recompile to use them. Only the code is redone, about as long as the first time.").arg(patches.tag)
                        : qsTr("Up to date (%1), and compiled into the game.").arg(patches.tag)
                }
            }
            BusyIndicator { visible: patches.status === "checking"; running: visible; implicitWidth: 28; implicitHeight: 28 }
            InkButton { visible: patches.status === "failed"; text: qsTr("Try Again"); onClicked: app.updatePatches() }
            InkButton {
                visible: patches.status !== "failed" && patches.status !== "checking" && patchCard.recompile
                prominent: true
                tint: Theme.warning
                text: qsTr("Recompile Now")
                enabled: !app.preparer.running && !app.playing
                onClicked: app.askRecompile()
            }
            InkButton {
                visible: patches.status !== "failed" && patches.status !== "checking" && !patchCard.recompile
                text: qsTr("Check for Updates")
                onClicked: app.updatePatches()
            }
        }
    }

    // ---- friends
    HudCard {
        visible: online.signedIn
        Layout.fillWidth: true
        heading: qsTr("Add a friend")
        GridLayout {
            width: parent.width
            columns: page.compact ? 1 : 2
            columnSpacing: 12
            rowSpacing: 8
            InkField {
                id: codeField
                mono: true
                Layout.fillWidth: true
                Accessible.name: qsTr("Friend code")
                placeholderText: qsTr("Friend code, SW-1234-5678-9012")
                onAccepted: online.sendRequest(text)
            }
            InkButton {
                text: qsTr("Send Request")
                enabled: codeField.text.replace(/\D/g, "").length === 12
                onClicked: online.sendRequest(codeField.text)
            }
        }
    }
    HudCard {
        visible: online.signedIn && (online.incoming.length > 0 || online.outgoing.length > 0)
        Layout.fillWidth: true
        heading: qsTr("Friend requests")
        ColumnLayout {
            width: parent.width
            spacing: 12
            InkText { visible: online.incoming.length > 0; text: qsTr("Received"); kind: "headline" }
            Repeater {
                model: online.incoming
                delegate: PlayerRow {
                    required property var modelData
                    player: modelData.other
                    subtitle: modelData.other.friendCode
                    InkButton { prominent: true; tint: Theme.lime; text: qsTr("Accept"); enabled: online.busy.indexOf(modelData.id) < 0
                        onClicked: online.accept(modelData.id, modelData.other.nickname) }
                    InkButton { text: qsTr("Decline"); enabled: online.busy.indexOf(modelData.id) < 0; onClicked: online.decline(modelData.id) }
                }
            }
            InkText { visible: online.outgoing.length > 0; text: qsTr("Sent"); kind: "headline" }
            Repeater {
                model: online.outgoing
                delegate: PlayerRow {
                    required property var modelData
                    player: modelData.other
                    subtitle: qsTr("Waiting for an answer")
                    InkButton { text: qsTr("Cancel"); enabled: online.busy.indexOf(modelData.id) < 0; onClicked: online.cancel(modelData.id) }
                }
            }
        }
    }
    HudCard {
        visible: online.signedIn
        Layout.fillWidth: true
        heading: qsTr("Friends")
        ColumnLayout {
            width: parent.width
            spacing: 12
            RowLayout {
                Layout.fillWidth: true
                InkText {
                    visible: online.friends.length > 0
                    text: qsTr("%1 online of %2").arg(online.friends.filter(f => f.online).length).arg(online.friends.length)
                    kind: "secondary"
                }
                Item { Layout.fillWidth: true }
                InkText { visible: !page.compact && online.refreshed !== ""; text: qsTr("Updated %1").arg(online.refreshed); kind: "caption" }
                InkButton { text: qsTr("Refresh"); onClicked: online.refresh() }
            }
            ColumnLayout {
                visible: online.friends.length === 0
                Layout.fillWidth: true
                Layout.topMargin: 10
                Layout.bottomMargin: 10
                InkText { text: qsTr("No friends yet"); kind: "headline"; Layout.alignment: Qt.AlignHCenter }
                InkText { text: qsTr("Share your friend code, or send a request with someone else's."); kind: "secondary"; Layout.alignment: Qt.AlignHCenter }
            }
            Repeater {
                model: online.friends
                delegate: PlayerRow {
                    id: friendRow
                    required property var modelData
                    player: modelData
                    subtitle: modelData.state === "PLAYING"
                        ? (modelData.playingThisGame ? qsTr("Playing %1").arg(app.gameName) : qsTr("Playing a game"))
                        : modelData.state === "ONLINE" ? qsTr("Online")
                        : modelData.state === "OFFLINE" ? qsTr("Offline") : qsTr("Status hidden")
                    presence: true
                    Text { visible: modelData.favorite; text: "★"; color: "#facc15"; font.pixelSize: 16 }
                    InkButton { text: "⋯"; onClicked: friendMenu.popup() }
                    Menu {
                        id: friendMenu
                        MenuItem { text: qsTr("Copy Friend Code"); enabled: modelData.friendCode !== ""; onTriggered: online.copy(modelData.friendCode) }
                        MenuItem { text: qsTr("Remove Friend…"); onTriggered: { removeDialog.who = modelData; removeDialog.open() } }
                    }
                }
            }
        }
    }
    Dialog {
        id: removeDialog
        property var who: ({})
        anchors.centerIn: Overlay.overlay
        width: Math.min(440, page.width - 32)
        modal: true
        title: qsTr("Remove %1 from your friends?").arg(who.nickname || "")
        standardButtons: Dialog.Ok | Dialog.Cancel
        palette.window: Theme.panel
        palette.windowText: Theme.text
        palette.button: Theme.panelRaised
        palette.buttonText: Theme.text
        background: HudPlate { cut: 16 }
        InkText { text: qsTr("You can send them a request again later.") }
        onAccepted: online.remove(who.id, who.nickname)
    }
}
