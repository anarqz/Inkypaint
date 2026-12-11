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
    cornerInk: Theme.magenta
    cornerSplat: "drip"
    cornerAngle: 160

    // while the page shows: the friends every 30 seconds, and the patches once
    readonly property bool showing: app.pane === "online"
    onShowingChanged: if (showing) page.visit()
    function visit() {
        if (!online.signedIn) return
        if (app.prepared && patches.status === "unknown") app.updatePatches()
        online.refresh()
    }
    Timer { interval: 30000; repeat: true; running: page.showing && online.signedIn; onTriggered: online.refresh() }

    Hero {
        title: online.signedIn ? qsTr("Online on LinkSol") : qsTr("Play online")
        subtitle: qsTr("Turf War, Salmon Run and your friends, on LinkSol, the community's servers. inkypaint talks to them with its own TLS: no console firmware needed.")
        glyph: "◉"
        ink: Theme.magenta
        angle: 16
    }
    Banner { visible: online.error !== ""; text: online.error; Layout.fillWidth: true }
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
    SignInCard { visible: !online.signedIn; Layout.fillWidth: true }
    Connections {
        target: online
        function onChanged() {
            if (!online.signedIn) return
            if (page.showing && app.prepared && patches.status === "unknown") app.updatePatches()
        }
        function onRequestSent() { codeField.text = "" }
    }

    // ---- the account
    GlassCard {
        visible: online.signedIn
        Layout.fillWidth: true
        tint: Theme.purple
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
                    InkText { text: online.me.nickname || online.username; kind: "title"; font.pixelSize: 22 }
                    InkText { text: "@" + (online.me.login || online.username); kind: "secondary" }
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
            RowLayout {
                Layout.fillWidth: true
                spacing: 16
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    InkText { text: qsTr("Play online"); kind: "headline" }
                    InkText { text: qsTr("The game signs in to LinkSol as you when it starts. Off, it plays offline."); kind: "caption"; Layout.fillWidth: true }
                }
                InkSwitch { checked: online.playsOnline; enabled: !app.playing; onToggled: online.setPlaysOnline(checked) }
                InkButton { text: qsTr("Sign Out"); destructive: true; enabled: !app.playing; onClicked: online.signOut() }
            }
            InkText { visible: app.playing; text: qsTr("Changes here apply the next time the game starts."); kind: "caption" }
        }
    }

    // ---- a LinkSol dev server on this computer, for testing fests and saves
    GlassCard {
        Layout.fillWidth: true
        ColumnLayout {
            width: parent.width
            spacing: 12
            RowLayout {
                Layout.fillWidth: true
                spacing: 16
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    InkText { text: qsTr("Dev server"); kind: "headline" }
                    InkText {
                        text: qsTr("Plays on a LinkSol dev server on this computer (scripts/dev-server.sh in switchnet), not on LinkSol. The game gets an account of this computer's own there, made when it first signs in, and the dev server's saves start maxed out. The dev server's cloud save replaces the game's while it plays there.")
                        kind: "caption"; Layout.fillWidth: true
                    }
                }
                InkSwitch {
                    checked: online.devServer
                    enabled: !app.playing && (checked || caField.text.trim() !== "")
                    onToggled: online.setDevServer(checked, caField.text)
                }
            }
            InkField {
                id: caField
                mono: true
                Layout.fillWidth: true
                enabled: !app.playing
                text: online.devCaFile
                placeholderText: qsTr("The dev server's CA file (scripts/dev-server.sh env names it)")
                onEditingFinished: if (online.devServer) online.setDevServer(true, text)
            }
        }
    }

    // ---- the patches LinkSol needs in the game's code, and the recompile that puts them there
    GlassCard {
        id: patchCard
        visible: online.signedIn && app.prepared
        readonly property bool recompile: patches.status !== "checking" && (app.settings.revision >= 0 && patches.tag.length >= 0 && app.patchesNeedRecompile())
        Layout.fillWidth: true
        tint: recompile ? Theme.lime : "transparent"
        RowLayout {
            width: parent.width
            spacing: 14
            Text {
                text: patchCard.recompile ? "🔨" : patches.status === "failed" ? "⚠" : patches.status === "current" ? "✔" : "🩹"
                color: patchCard.recompile ? Theme.lime : Theme.purple
                font.pixelSize: 22
                Layout.preferredWidth: 32
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3
                InkText { text: qsTr("Game patches"); kind: "headline" }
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
                tint: Theme.lime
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
    GlassCard {
        visible: online.signedIn
        Layout.fillWidth: true
        RowLayout {
            width: parent.width
            spacing: 12
            Text { text: "＋"; color: Theme.purple; font.pixelSize: 20 }
            InkField {
                id: codeField
                mono: true
                Layout.fillWidth: true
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
    GlassCard {
        visible: online.signedIn && (online.incoming.length > 0 || online.outgoing.length > 0)
        Layout.fillWidth: true
        ColumnLayout {
            width: parent.width
            spacing: 12
            InkText { visible: online.incoming.length > 0; text: qsTr("Friend requests"); kind: "headline" }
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
    GlassCard {
        visible: online.signedIn
        Layout.fillWidth: true
        ColumnLayout {
            width: parent.width
            spacing: 12
            RowLayout {
                Layout.fillWidth: true
                InkText { text: qsTr("Friends"); kind: "headline" }
                InkText {
                    visible: online.friends.length > 0
                    text: qsTr("%1 online of %2").arg(online.friends.filter(f => f.online).length).arg(online.friends.length)
                    kind: "secondary"
                }
                Item { Layout.fillWidth: true }
                InkText { visible: online.refreshed !== ""; text: "Updated " + online.refreshed; kind: "caption"; color: Theme.tertiary }
                InkButton { text: "↻"; onClicked: online.refresh(); ToolTip.visible: hovered; ToolTip.text: qsTr("Refresh") }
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
                    subtitle: modelData.activity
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
        modal: true
        title: qsTr("Remove %1 from your friends?").arg(who.nickname || "")

        standardButtons: Dialog.Ok | Dialog.Cancel
        Text { text: qsTr("You can send them a request again later.") }
        onAccepted: online.remove(who.id, who.nickname)
    }
}
