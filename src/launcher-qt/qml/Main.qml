// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

ApplicationWindow {
    id: window
    width: 1120
    height: 740
    minimumWidth: app.gamingMode ? 640 : 900
    minimumHeight: app.gamingMode ? 480 : 620
    visibility: app.gamingMode ? Window.FullScreen : Window.Windowed
    visible: true
    title: "inkypaint"
    color: Theme.night
    font.family: Theme.family

    readonly property var panes: [
        { id: "play", title: "Play", glyph: "▶" },
        { id: "online", title: "Online", glyph: "◉" },
        { id: "settings", title: "Settings", glyph: "⚙" },
        { id: "files", title: "Game Files", glyph: "▤" }
    ]

    onActiveChanged: if (active && !app.playing) app.refreshOnFocus()

    Connections {
        target: app
        function onChanged() {
            if (app.recompileAsk.length > 0 && !recompilePopup.visible) recompilePopup.open()
            else if (app.recompileAsk.length === 0 && recompilePopup.visible) recompilePopup.close()
        }
    }

    Popup {
        id: recompilePopup
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        width: 460
        padding: 0
        closePolicy: Popup.CloseOnEscape
        onClosed: app.answerRecompile(false)
        onAboutToShow: cancelRecompile.forceActiveFocus()
        Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
        background: Rectangle { radius: 22; color: Theme.dusk; border.color: Theme.glassBorder; border.width: 1 }
        contentItem: ColumnLayout {
            spacing: 14
            InkText {
                text: "Recompile " + app.gameName + "?"
                kind: "title"
                wrapMode: Text.WordWrap
                Layout.fillWidth: true; Layout.margins: 24; Layout.bottomMargin: 0
            }
            InkText {
                text: "This rebuilds the native x86-64 AOT + Vulkan executable from your extracted game files (applying any installed GRID0+ patches). Your saves and settings stay intact."
                kind: "secondary"
                wrapMode: Text.WordWrap
                Layout.fillWidth: true; Layout.leftMargin: 24; Layout.rightMargin: 24
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 24
                Layout.topMargin: 6
                spacing: 10
                Item { Layout.fillWidth: true }
                InkButton {
                    text: "Recompile"
                    destructive: true
                    onClicked: app.answerRecompile(true)
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }
                InkButton {
                    id: cancelRecompile
                    text: "Cancel"
                    prominent: true
                    onClicked: app.answerRecompile(false)
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }
            }
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillHeight: true
            Layout.preferredWidth: 220
            color: Qt.rgba(0.10, 0.06, 0.22, 1)
            border.color: Qt.rgba(1, 1, 1, 0.06)
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 12
                anchors.topMargin: 18
                spacing: 4
                Rectangle {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 8
                    height: 58
                    radius: 14
                    color: Qt.rgba(1, 1, 1, 0.07)
                    border.color: Qt.rgba(Theme.lime.r, Theme.lime.g, Theme.lime.b, 0.45)
                    border.width: 1
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 10
                        SplatMark { splat: "burst"; color: Theme.lime; size: 30 }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 0
                            InkText { text: app.gameName; kind: "headline"; Layout.fillWidth: true; elide: Text.ElideRight; wrapMode: Text.NoWrap }
                            InkText { text: app.prepared ? app.gameVersion + " · nxnative" : "Not set up"; kind: "caption"; Layout.fillWidth: true; elide: Text.ElideRight }
                        }
                    }
                }
                Repeater {
                    model: window.panes
                    delegate: Rectangle {
                        required property var modelData
                        activeFocusOnTab: true
                        Keys.onSpacePressed: app.pane = modelData.id
                        Keys.onReturnPressed: app.pane = modelData.id
                        readonly property bool selected: app.pane === modelData.id
                        Layout.fillWidth: true
                        height: 42
                        radius: 12
                        border.color: activeFocus ? Theme.lime : "transparent"
                        border.width: activeFocus ? 3 : 0
                        color: selected ? Qt.rgba(0.36, 0.24, 0.96, 0.55) : hover.containsMouse ? Qt.rgba(1, 1, 1, 0.06) : "transparent"
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14
                            anchors.rightMargin: 12
                            spacing: 12
                            Text { text: modelData.glyph; color: selected ? Theme.lime : Theme.secondary; font.pixelSize: 15 }
                            InkText { text: modelData.title; kind: "headline"; Layout.fillWidth: true; wrapMode: Text.NoWrap }
                            Rectangle {
                                readonly property string label: modelData.id === "files" && app.preparer.running
                                        ? (app.preparer.fraction > 0 && app.preparer.fraction < 1 ? Math.floor(app.preparer.fraction * 100) + "%" : "…")
                                        : modelData.id === "online" && app.online.incoming.length > 0 ? String(app.online.incoming.length) : ""
                                visible: label !== ""
                                radius: 9
                                color: Qt.rgba(1, 1, 1, 0.14)
                                implicitWidth: badge.implicitWidth + 14
                                implicitHeight: 20
                                Text { id: badge; anchors.centerIn: parent; text: parent.label; color: Theme.text; font.pixelSize: 12; font.weight: Font.Bold }
                            }
                        }
                        MouseArea { id: hover; anchors.fill: parent; hoverEnabled: true; onClicked: app.pane = modelData.id; cursorShape: Qt.PointingHandCursor }
                    }
                }
                Item { Layout.fillHeight: true }
                Row {
                    spacing: 8
                    Layout.margins: 6
                    SplatMark { splat: "drip"; color: Theme.purple; size: 30; angle: -18 }
                    InkText { text: "inkypaint"; kind: "ink"; inkSize: 20; anchors.verticalCenter: parent.verticalCenter }
                }
                InkText {
                    text: "v" + app.version
                    kind: "caption"
                    Layout.leftMargin: 8
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            InkBackdrop { anchors.fill: parent; clip: true; visible: app.pane === "play" }
            StackLayout {
                anchors.fill: parent
                currentIndex: Math.max(0, ["play", "online", "settings", "files"].indexOf(app.pane))
                PlayPage {}
                OnlinePage {}
                SettingsPage {}
                FilesPage {}
            }
        }
    }
}
