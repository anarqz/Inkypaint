// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// The game chooser: one card for each game the launcher runs. A game that is set up plays from here, one that is not
// goes to Game Files to be set up. Main.qml opens it at the start when two games are set up, and the sidebar's game
// card opens it at any time. Choosing the game that is already selected just closes it
Popup {
    id: chooser
    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(Overlay.overlay ? Overlay.overlay.width - 48 : 760, 760)
    padding: 0
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    Overlay.modal: Rectangle { color: Qt.rgba(0.03, 0.01, 0.09, 0.78) }
    background: Rectangle { radius: 26; color: Theme.dusk; border.color: Theme.glassBorder; border.width: 1 }

    // each game's ink and one line about it; the games themselves come from AppModel::games
    readonly property var looks: [
        { tint: Theme.lime, splat: "burst", line: QT_TR_NOOP("Turf wars, Salmon Run and the Splatfests, online on LinkSol.") },
        { tint: Theme.orange, splat: "streak", line: QT_TR_NOOP("The single-player expedition. Experimental: it needs your decrypted dump.") }
    ]

    function choose(game) {
        if (!game.selected) app.gameIndex = game.index
        else if (!game.installed) app.pane = "files"
        close()
    }

    contentItem: ColumnLayout {
        spacing: 18
        ColumnLayout {
            Layout.fillWidth: true
            Layout.margins: 28
            Layout.bottomMargin: 0
            spacing: 4
            InkText { text: qsTr("Choose your game"); kind: "ink"; inkSize: 30 }
            InkText {
                text: app.installedCount > 1 ? qsTr("Both games are set up. Pick what to play.") : qsTr("Pick a game to play or to set up.")
                kind: "secondary"
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 28
            Layout.rightMargin: 28
            spacing: 16
            Repeater {
                model: app.games
                delegate: Rectangle {
                    id: card
                    required property var modelData
                    readonly property var look: chooser.looks[modelData.index]
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    implicitHeight: 250
                    radius: 22
                    color: Qt.rgba(look.tint.r, look.tint.g, look.tint.b, hover.containsMouse ? 0.24 : 0.14)
                    border.width: modelData.selected ? 2 : 1
                    border.color: modelData.selected ? look.tint : Qt.rgba(look.tint.r, look.tint.g, look.tint.b, 0.4)
                    Accessible.role: Accessible.Button
                    Accessible.name: (modelData.installed ? qsTr("%1, ready") : qsTr("%1, not set up")).arg(modelData.name)
                    SplatMark {
                        splat: card.look.splat
                        color: Qt.rgba(card.look.tint.r, card.look.tint.g, card.look.tint.b, 0.35)
                        size: 150
                        angle: card.modelData.index ? 24 : -14
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: -18
                    }
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 22
                        spacing: 6
                        Rectangle {
                            radius: 10
                            color: card.modelData.installed ? Qt.rgba(0.80, 0.95, 0.20, 0.22) : Qt.rgba(1, 1, 1, 0.12)
                            implicitWidth: status.implicitWidth + 18
                            implicitHeight: 22
                            Text {
                                id: status
                                anchors.centerIn: parent
                                text: card.modelData.installed ? qsTr("Ready to play") : qsTr("Not set up")
                                color: card.modelData.installed ? Theme.lime : Theme.secondary
                                font.pixelSize: 12
                                font.weight: Font.Bold
                            }
                        }
                        Item { Layout.fillHeight: true }
                        InkText { text: card.modelData.name; kind: "title"; Layout.fillWidth: true; wrapMode: Text.WordWrap }
                        InkText { text: card.modelData.version; kind: "caption" }
                        InkText { text: qsTr(card.look.line); kind: "secondary"; Layout.fillWidth: true; wrapMode: Text.WordWrap }
                        InkButton {
                            Layout.topMargin: 8
                            prominent: true
                            tint: card.look.tint
                            text: card.modelData.installed ? qsTr("Play") : qsTr("Set up")

                            onClicked: chooser.choose(card.modelData)
                        }
                    }
                    MouseArea {
                        id: hover
                        anchors.fill: parent
                        z: -1
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: chooser.choose(card.modelData)
                    }
                }
            }
        }
        Item { Layout.preferredHeight: 10 }
    }
}
