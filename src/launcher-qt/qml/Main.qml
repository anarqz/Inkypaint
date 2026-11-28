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
        { id: "play", title: QT_TR_NOOP("Play"), glyph: "▶" },
        { id: "online", title: QT_TR_NOOP("Online"), glyph: "◉" },
        { id: "settings", title: QT_TR_NOOP("Settings"), glyph: "⚙" },
        { id: "mods", title: QT_TR_NOOP("Mods"), glyph: "✚" },
        { id: "files", title: QT_TR_NOOP("Game Files"), glyph: "▤" }
    ]

    // the game's settings and the preparation, read again when the window comes back to the front
    onActiveChanged: if (active && !app.playing) app.refresh()

    // Escape in the game, started from here: the launcher asks before the game closes (AppModel::quitRequested)
    Connections {
        target: app
        function onQuitRequested() {
            if (quitPopup.opened) return
            quitPopup.open()
            window.raise()
            window.requestActivate() // a Wayland compositor may refuse, the popup still waits
        }
        function onChanged() { // the game ended by itself: nothing left to ask
            if (!app.playing && quitPopup.opened) { quitPopup.answered = true; quitPopup.close() }
        }
    }

    GameChooser { id: chooser }

    // the launcher opens on the game picked last; the game card at the top left opens the chooser
    Component.onCompleted: {
        if (updater.justUpdated) updater.changed()
    }

    // the notes of a release: its commits and their messages. Shown before an update (the banner) and after one
    Popup {
        id: notesPopup
        property string heading
        property string releaseTag: ""
        property bool history: false
        property string selectedTag: ""
        readonly property var releases: updater.releaseHistory
        readonly property var selectedRelease: releases.find(item => item.value === selectedTag) || releases[0]
        readonly property string detailTag: history ? (selectedRelease ? selectedRelease.value : "") : releaseTag
        function refreshDetails() {
            if (opened && detailTag && updater.historyStatus !== "Loading release notes…")
                updater.loadReleaseDetails(detailTag)
        }
        onDetailTagChanged: Qt.callLater(refreshDetails)
        onOpened: Qt.callLater(refreshDetails)
        Connections {
            target: updater
            function onHistoryChanged() { Qt.callLater(notesPopup.refreshDetails) }
        }
        function openHistory() {
            history = true
            selectedTag = ""
            updater.loadHistory()
            open()
        }
        function openRelease(tag, title) {
            history = false
            releaseTag = tag
            heading = title
            updater.loadHistory()
            open()
        }
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(640, window.width - 60)
        height: Math.min(560, window.height - 60)
        padding: 0
        closePolicy: Popup.CloseOnEscape
        onClosed: {
            if (!history && updater.justUpdated) updater.closeUpdated()
            history = false
        }
        Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
        background: Rectangle { radius: 22; color: Theme.dusk; border.color: Theme.glassBorder; border.width: 1 }
        contentItem: ColumnLayout {
            spacing: 10
            InkText { text: notesPopup.history ? qsTr("Release notes") : notesPopup.heading; kind: "title"; Layout.fillWidth: true; Layout.margins: 24; Layout.bottomMargin: 0 }
            InkChoice {
                visible: notesPopup.history && notesPopup.releases.length > 0
                Layout.leftMargin: 24
                Accessible.name: qsTr("Release version")
                options: notesPopup.releases
                current: notesPopup.selectedRelease ? notesPopup.selectedRelease.value : ""
                onPicked: value => notesPopup.selectedTag = value
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.leftMargin: 24
                Layout.rightMargin: 24
                clip: true
                contentWidth: availableWidth
                ColumnLayout {
                    width: parent.width
                    spacing: 8
                    InkText { text: qsTr("Commits"); kind: "title"; Layout.fillWidth: true }
                    InkText {
                        visible: text.length > 0
                        text: updater.historyStatus === "Loading release notes…" || !notesPopup.detailTag
                              ? qsTr(updater.historyStatus) : updater.commitStatus

                        kind: "secondary"
                        Layout.fillWidth: true
                    }
                    Repeater {
                        model: updater.historyStatus === "Loading release notes…" ? [] : updater.releaseCommits
                        delegate: ColumnLayout {
                            required property var modelData
                            property bool expanded: false
                            Layout.fillWidth: true
                            RowLayout {
                                Layout.fillWidth: true
                                InkText {
                                    text: "<b>" + modelData.id + "</b> · " + modelData.title
                                          .replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
                                    textFormat: Text.StyledText
                                    Layout.fillWidth: true
                                }
                                InkButton {
                                    text: expanded ? "▴" : "▾"
                                    Accessible.name: expanded ? qsTr("Hide commit message") : qsTr("Show commit message")
                                    onClicked: expanded = !expanded
                                }
                            }
                            InkText {
                                visible: expanded
                                text: modelData.message
                                textFormat: Text.PlainText
                                kind: "secondary"
                                Layout.fillWidth: true
                            }
                        }
                    }
                    InkText { text: qsTr("Release Note"); kind: "title"; Layout.fillWidth: true; Layout.topMargin: 12 }
                    TextArea {
                        Layout.fillWidth: true
                        readOnly: true
                        wrapMode: TextEdit.Wrap
                        textFormat: TextEdit.MarkdownText
                        text: updater.historyStatus === "Loading release notes…" || !notesPopup.detailTag
                              ? qsTr(updater.historyStatus) : updater.releaseNote || qsTr("This release has no notes.")
                        color: Theme.text
                        font.family: Theme.family
                        background: null
                        onLinkActivated: link => Qt.openUrlExternally(link)
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 24
                Layout.topMargin: 6
                Item { Layout.fillWidth: true }
                InkButton { text: qsTr("Close"); prominent: true; onClicked: notesPopup.close() }
            }
        }
    }
    // the first start after an update: what the update brought
    Connections {
        target: updater
        function onChanged() {
            if (updater.justUpdated && !notesPopup.opened) {
                notesPopup.openRelease(updater.updatedVersion, qsTr("inkypaint %1 is installed").arg(updater.updatedVersion))
            }
        }
    }

    // ---- every Recompile button asks here first (app.askRecompile): Cancel, in focus, and Escape change nothing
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
        onClosed: app.answerRecompile(false) // Escape; answered already, it does nothing
        onAboutToShow: cancelRecompile.forceActiveFocus()
        Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
        background: Rectangle { radius: 22; color: Theme.dusk; border.color: Theme.glassBorder; border.width: 1 }
        contentItem: ColumnLayout {
            spacing: 14
            InkText {
                text: qsTr("Are you sure you want to recompile %1?").arg(app.gameName)
                kind: "title"
                wrapMode: Text.WordWrap
                Layout.fillWidth: true; Layout.margins: 24; Layout.bottomMargin: 0
            }
            InkText {
                text: (app.prepared ? qsTr("The old recompiled game is deleted now, and the new one is recompiled in its place. Your saves, mods and settings stay.") + " " : "")
                      + qsTr("The game can't be played until it finishes, which can take a while.")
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
                    text: qsTr("Recompile")
                    destructive: true
                    onClicked: app.answerRecompile(true)
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }
                InkButton {
                    id: cancelRecompile
                    text: qsTr("Cancel")
                    prominent: true
                    onClicked: app.answerRecompile(false)
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }
            }
        }
    }

    Popup {
        id: quitPopup
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        width: 420
        padding: 0
        closePolicy: Popup.CloseOnEscape
        onClosed: if (!answered) app.answerQuit(false) // Escape: keep playing
        onAboutToShow: { answered = false; keepPlaying.forceActiveFocus() }
        property bool answered: false
        Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
        background: Rectangle { radius: 22; color: Theme.dusk; border.color: Theme.glassBorder; border.width: 1 }
        contentItem: ColumnLayout {
            spacing: 14
            InkText { text: qsTr("Close %1?").arg(app.gameName); kind: "title"; Layout.fillWidth: true; Layout.margins: 24; Layout.bottomMargin: 0 }
            InkText { text: qsTr("The game will close."); kind: "secondary"; Layout.fillWidth: true; Layout.leftMargin: 24; Layout.rightMargin: 24 }
            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 24
                Layout.topMargin: 6
                spacing: 10
                Item { Layout.fillWidth: true }
                InkButton {
                    text: qsTr("Close the game")
                    destructive: true
                    onClicked: { quitPopup.answered = true; quitPopup.close(); app.answerQuit(true) }
                }
                InkButton {
                    id: keepPlaying
                    text: qsTr("Keep playing")
                    prominent: true
                    onClicked: { quitPopup.answered = true; quitPopup.close(); app.answerQuit(false) }
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }
            }
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle { // the sidebar
            Layout.fillHeight: true
            Layout.preferredWidth: 220
            color: Qt.rgba(0.10, 0.06, 0.22, 1)
            border.color: Qt.rgba(1, 1, 1, 0.06)
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 12
                anchors.topMargin: 18
                spacing: 4
                Rectangle { // the game card: which game this is, and the way to the chooser
                    activeFocusOnTab: enabled
                    enabled: !app.playing && !app.preparer.running
                    Keys.onSpacePressed: chooser.open()
                    Keys.onReturnPressed: chooser.open()
                    Layout.fillWidth: true
                    Layout.bottomMargin: 8
                    height: 58
                    radius: 14
                    readonly property color ink: app.raiders ? Theme.orange : Theme.lime
                    color: gameHover.containsMouse ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(1, 1, 1, 0.07)
                    border.color: activeFocus ? Theme.lime : Qt.rgba(ink.r, ink.g, ink.b, 0.45)
                    border.width: activeFocus ? 3 : 1
                    opacity: app.playing || app.preparer.running ? 0.6 : 1
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Game: %1. Choose another game").arg(app.gameName)
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 10
                        SplatMark { splat: app.raiders ? "streak" : "burst"; color: parent.parent.ink; size: 30 }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 0
                            InkText { text: app.gameName; kind: "headline"; Layout.fillWidth: true; elide: Text.ElideRight; wrapMode: Text.NoWrap }
                            InkText { text: app.prepared ? app.gameVersion : qsTr("Not set up"); kind: "caption"; Layout.fillWidth: true; elide: Text.ElideRight }
                        }
                        Text { text: "⌄"; color: Theme.secondary; font.pixelSize: 18 }
                    }
                    MouseArea {
                        id: gameHover
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: !app.playing && !app.preparer.running
                        cursorShape: Qt.PointingHandCursor
                        onClicked: chooser.open()
                    }
                }
                Repeater {
                    model: window.panes
                    delegate: Rectangle {
                        required property var modelData
                        activeFocusOnTab: true
                        Keys.onSpacePressed: app.pane = modelData.id
                        Keys.onReturnPressed: app.pane = modelData.id
                        readonly property bool selected: app.pane === modelData.id || (modelData.id === "settings" && ["keyboardInput", "controllerInput"].includes(app.pane))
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
                            InkText { text: qsTr(modelData.title); kind: "headline"; Layout.fillWidth: true; wrapMode: Text.NoWrap }
                            Rectangle { // the badge: the preparation's percent, or incoming requests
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
                Row { // the app's name, inked
                    spacing: 8
                    Layout.margins: 6
                    SplatMark { splat: "drip"; color: Theme.purple; size: 30; angle: -18 }
                    InkText { text: "inkypaint"; kind: "ink"; inkSize: 20; anchors.verticalCenter: parent.verticalCenter }
                    InkText { text: "v" + app.version; kind: "caption"; anchors.verticalCenter: parent.verticalCenter; Accessible.name: qsTr("Inkypaint version %1").arg(app.version) }
                }
                InkButton {
                    text: qsTr("Release notes")
                    Layout.leftMargin: 6
                    onClicked: notesPopup.openHistory()
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            // the Play screen's ink, under the update banner and the page alike: the banner is one more card on it, as
            // the Play button is, and the splats cross the banner's line as they cross the page
            InkBackdrop { anchors.fill: parent; clip: true; visible: app.pane === "play" }
        ColumnLayout {
            anchors.fill: parent
            spacing: 0
            Rectangle { // a newer release on Forgejo, or the update's progress
                visible: updater.state !== "idle"
                Layout.fillWidth: true
                Layout.margins: visible ? 12 : 0
                Layout.bottomMargin: 0
                implicitHeight: visible ? updateRow.implicitHeight + 20 : 0
                radius: 16
                color: Qt.rgba(Theme.purple.r, Theme.purple.g, Theme.purple.b, 0.2)
                border.color: Qt.rgba(Theme.purple.r, Theme.purple.g, Theme.purple.b, 0.5)
                RowLayout {
                    id: updateRow
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; margins: 14 }
                    spacing: 10
                    InkText {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: updater.state === "downloading" ? qsTr("Downloading inkypaint %1 (%2%)").arg(updater.version).arg(Math.round(updater.progress * 100))
                            : updater.state === "failed" ? qsTr("The update failed. %1").arg(updater.error)
                            : qsTr("inkypaint %1 is out.").arg(updater.version)
                    }
                    InkButton {
                        visible: updater.state === "available"
                        prominent: true
                        text: updater.canApply ? qsTr("Update and restart") : qsTr("See what's new")
                        enabled: !app.playing
                        onClicked: updater.install()
                    }
                    InkButton {
                        visible: updater.state === "available" && updater.canApply
                        text: qsTr("What's new")
                        onClicked: notesPopup.openRelease(updater.version, "inkypaint " + updater.version)
                    }
                    InkButton { visible: updater.state === "failed"; text: qsTr("Open the page"); onClicked: updater.openPage() }
                    InkButton { visible: updater.state !== "downloading"; text: qsTr("Later")
; onClicked: updater.dismiss() }
                }
            }
            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: ["play", "online", "settings", "mods", "files", "keyboardInput", "controllerInput"].indexOf(app.pane)
                PlayPage {}
                OnlinePage {}
                SettingsPage {}
                ModsPage {}
                FilesPage {}
                SettingsPage { inputPage: "keyboard" }
                SettingsPage { inputPage: "controller" }
            }
        }
        }
    }
}
