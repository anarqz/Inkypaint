// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

PageScroll {
    id: page
    Dialog {
        id: confirmSupportLogs
        anchors.centerIn: parent
        title: "Send logs to GRID0+ support?"
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: app.uploadSupportLogs()
        contentItem: InkText {
            width: 360
            wrapMode: Text.WordWrap
            text: "Send the latest diagnostic log with your GRID0+ username. Logs may include local paths and system information."
        }
    }

    readonly property var prep: app.preparer
    readonly property bool downloading: app.setupStep === "downloadingPatches"
    readonly property bool showProgress: prep.running || prep.phase !== "idle" || downloading
    readonly property string osLabel: Qt.platform.os === "windows" ? "Windows" : Qt.platform.os === "osx" ? "macOS" : "Linux"

    Hero {
        title: app.prepared ? app.gameName + " is ready" : "Set up " + app.gameName
        subtitle: app.prepared ? "Prepared for " + page.osLabel + " x86-64 + Vulkan (nxnative)."
                               : "Point to an existing prepared folder, or compile directly from your Splatoon 3 base NSP, 11.3.0 update NSP, and prod.keys."
        glyph: "▤"
    }

    Banner {
        visible: !app.toolchainReady
        text: app.toolchainStatus
        Layout.fillWidth: true
    }

    // ---- setup
    ColumnLayout {
        visible: !page.showProgress && !app.prepared
        Layout.fillWidth: true
        spacing: 14

        DropArea {
            Layout.fillWidth: true
            implicitHeight: steps.implicitHeight
            onDropped: (drop) => { for (const u of drop.urls) app.sources.take(u.toString()) }
            ColumnLayout {
                id: steps
                width: parent.width
                spacing: 14
                GlassCard {
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 14
                        RowLayout { spacing: 12
                            StepBadge { number: 1; done: app.sources.base !== "" && app.sources.update !== "" }
                            InkText { text: "The game"; kind: "title" } }
                        FileRow { title: "Splatoon 3"; hint: "The base game's NSP (0100C2500FC20000)"; path: app.sources.base; onChoose: page.pick("base") }
                        FileRow { title: "Update 11.3.0"; hint: "The update's NSP (0100C2500FC20800, v2752512)"; path: app.sources.update; onChoose: page.pick("update") }
                    }
                }
                GlassCard {
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 14
                        RowLayout { spacing: 12
                            StepBadge { number: 2; done: app.sources.prodKeys !== "" }
                            InkText { text: "Your keys"; kind: "title" } }
                        FileRow { title: "prod.keys"; hint: "Dumped from your console"; path: app.sources.prodKeys; onChoose: page.pick("prodKeys") }
                        FileRow { title: "title.keys"; hint: "Optional"; path: app.sources.titleKeys; onChoose: page.pick("titleKeys") }
                    }
                }
                GlassCard {
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 10
                        RowLayout { spacing: 12
                            StepBadge { number: 3; done: true }
                            InkText { text: "Where it goes"; kind: "title" } }
                        RowLayout {
                            Layout.fillWidth: true
                            InkText { text: "📁  " + app.dataFolder; font.family: Theme.mono; elide: Text.ElideMiddle; wrapMode: Text.NoWrap; Layout.fillWidth: true }
                            InkButton { text: "Change…"; onClicked: dataDialog.open() }
                        }
                        InkText { text: app.spaceLine + "  " + app.toolchainStatus; kind: "caption"; Layout.fillWidth: true }
                    }
                }
            }
        }
        Row {
            spacing: 12
            InkButton {
                prominent: true
                large: true
                text: "Prepare " + app.gameName
                iconText: "✦"
                enabled: (app.sources.complete || app.extracted) && app.toolchainReady && app.setupStep === "idle"
                onClicked: app.requestPrepare()
            }
            InkButton { text: "Find in a Folder…"; anchors.verticalCenter: parent.verticalCenter; onClicked: scanDialog.open() }
        }
        InkText {
            text: Qt.platform.os === "windows"
                ? "Compiles the native Windows x86-64 + Vulkan build using the bundled toolchain (no MSYS2 or .NET install required). Drop NSP/keys files here, or pick a folder."
                : "Compiles the native " + page.osLabel + " x86-64 + Vulkan build using your system compiler toolchain (clang, cmake, ninja). Drop NSP/keys files here, or pick a folder."
            kind: "caption"
            Layout.fillWidth: true
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.glassBorder; Layout.topMargin: 6; Layout.bottomMargin: 6 }
        InkText { text: "Already have a prepared nxnative copy?"; kind: "headline" }
        InkText { text: "Choose your existing 0100C2500FC20000-work folder (or let Inkypaint detect it automatically)."; kind: "secondary"; Layout.fillWidth: true }
        Row {
            spacing: 10
            InkButton { text: "Use Existing Prepared Folder…"; onClicked: dataDialog.open() }
            InkButton { text: "Auto-Detect Local Copy"; onClicked: { app.autoFindLocalGame(); page.dataMessage = app.prepared ? "" : "Couldn't auto-detect a prepared folder. Choose it manually." } }
        }
        InkText {
            visible: page.dataMessage !== ""
            text: page.dataMessage
            color: Theme.orange
            Layout.fillWidth: true
        }
    }

    // ---- preparing
    ColumnLayout {
        visible: page.showProgress
        Layout.fillWidth: true
        spacing: 14
        GlassCard {
            Layout.fillWidth: true
            tint: prep.phase === "done" ? Theme.lime : prep.phase === "failed" ? Theme.orange : "transparent"
            ColumnLayout {
                width: parent.width
                spacing: 14
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    StepBadge { number: prep.phase === "recompiling" ? 2 : 1; color: Theme.magenta; done: prep.phase === "done" }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        InkText {
                            kind: "title"
                            text: page.downloading ? "Getting GRID0+'s patches" : ({ idle: "Getting ready", extracting: "Extracting game files", recompiling: "Compiling for " + page.osLabel + " x86-64",
                                     done: "All done", failed: "Preparing stopped" })[prep.phase]
                        }
                        InkText {
                            text: page.downloading ? "Downloading them first, so the game is compiled with them once." : prep.detail
                            kind: "secondary"
                            Layout.fillWidth: true
                        }
                    }
                    BusyIndicator { visible: page.downloading || (prep.running && (prep.fraction <= 0 || prep.fraction >= 1)); running: visible; implicitWidth: 28; implicitHeight: 28 }
                    InkText {
                        visible: prep.running && prep.fraction > 0 && prep.fraction < 1
                        text: Math.floor(prep.fraction * 100) + "%"
                        kind: "ink"
                        inkSize: 26
                    }
                }
                ProgressBar {
                    visible: prep.running && prep.fraction > 0 && prep.fraction < 1
                    Layout.fillWidth: true
                    value: prep.fraction
                    background: Rectangle { implicitHeight: 8; radius: 4; color: Qt.rgba(1, 1, 1, 0.12) }
                    contentItem: Item {
                        Rectangle { width: parent.width * prep.fraction; height: parent.height; radius: 4; color: Theme.lime }
                    }
                }
                InkText {
                    visible: prep.running && prep.started !== ""
                    text: "Started " + prep.started + ". You can leave this running."
                    kind: "caption"
                }
                InkText { visible: prep.phase === "failed"; text: prep.failure; color: Theme.orange; Layout.fillWidth: true }
                RowLayout {
                    Layout.fillWidth: true
                    InkButton { visible: prep.running; text: "Stop"; onClicked: prep.cancel() }
                    InkButton {
                        visible: prep.phase === "done"
                        prominent: true
                        tint: Theme.lime
                        text: "Play " + app.gameName
                        iconText: "▶"
                        onClicked: { prep.reset(); app.refresh(); app.pane = "play" }
                    }
                    InkButton { visible: prep.phase === "failed"; prominent: true; text: "Try Again"; onClicked: app.prepare() }
                    InkButton { visible: prep.phase === "failed"; text: "Back"; onClicked: prep.reset() }
                    Item { Layout.fillWidth: true }
                    InkButton { text: details.visible ? "Hide Details" : "Details"; onClicked: details.visible = !details.visible }
                }
            }
        }
        Rectangle {
            id: details
            visible: false
            Layout.fillWidth: true
            Layout.preferredHeight: 240
            radius: 16
            color: Qt.rgba(0, 0, 0, 0.35)
            ListView {
                id: logView
                anchors.fill: parent
                anchors.margins: 12
                clip: true
                model: prep.log
                onCountChanged: positionViewAtEnd()
                delegate: Text {
                    required property string modelData
                    width: logView.width
                    text: modelData
                    color: Theme.secondary
                    font.family: Theme.mono
                    font.pixelSize: 12
                    wrapMode: Text.WrapAnywhere
                }
                ScrollBar.vertical: ScrollBar {}
            }
        }
    }

    // ---- ready
    ColumnLayout {
        visible: !page.showProgress && app.prepared
        Layout.fillWidth: true
        spacing: 14
        GlassCard {
            Layout.fillWidth: true
            ColumnLayout {
                width: parent.width
                spacing: 10
                InkText { text: "Recompile"; kind: "headline" }
                InkText {
                    text: "Rebuild the native x86-64 AOT + Vulkan executable from your extracted files (for example, after downloading GRID0+ patches)."
                    kind: "secondary"
                    Layout.fillWidth: true
                }
                Row {
                    spacing: 10
                    InkButton { text: "Recompile…"; enabled: app.extracted && app.toolchainReady && app.setupStep === "idle"; onClicked: app.askRecompile(false) }
                    InkButton { text: "Use Another Folder…"; onClicked: dataDialog.open() }
                }
                InkText { text: app.toolchainStatus; kind: "caption"; Layout.fillWidth: true }
            }
        }
        GlassCard {
            Layout.fillWidth: true
            tint: Theme.lime
            ColumnLayout {
                width: parent.width
                spacing: 12
                RowLayout { InkText { text: "Game"; kind: "secondary"; Layout.preferredWidth: 110 } InkText { text: app.gameName + " " + app.gameVersion + " (nxnative Vulkan)" } }
                RowLayout {
                    Layout.fillWidth: true
                    InkText { text: "Game folder"; kind: "secondary"; Layout.preferredWidth: 110 }
                    InkText { text: app.dataFolder; font.family: Theme.mono; elide: Text.ElideMiddle; wrapMode: Text.NoWrap; Layout.fillWidth: true }
                }
                Row {
                    spacing: 10
                    InkButton { text: Qt.platform.os === "windows" ? "Show in Explorer" : "Show in Files"; onClicked: app.revealGameFolder() }
                    InkButton { text: "Show Game Log"; onClicked: app.revealGameLog() }
                    InkButton { text: "Show Save Location"; onClicked: app.revealSaveLocation() }
                }
                InkText {
                    visible: app.saveNote.length > 0
                    text: app.saveNote
                    kind: "caption"
                    color: Theme.orange
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }
                InkButton {
                    text: "Send Logs to GRID0+ Support…"
                    enabled: app.online.signedIn && !app.playing && !app.online.busy.includes("supportLogs")
                    onClicked: confirmSupportLogs.open()
                }
                InkText {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                    text: app.online.supportLogResult
                }
            }
        }
    }

    property string dataMessage: ""
    property string slot: ""
    function pick(which) { slot = which; fileDialog.open() }

    FileDialog {
        id: fileDialog
        title: "Choose a file"
        nameFilters: page.slot === "base" || page.slot === "update" ? ["Switch packages (*.nsp *.xci)", "All files (*)"]
                   : ["Keys (*.keys)", "All files (*)"]
        onAccepted: app.sources.setSlot(page.slot, selectedFile.toString())
    }
    FolderDialog {
        id: scanDialog
        title: "Choose the folder that holds the game NSPs and prod.keys"
        onAccepted: app.sources.scan(selectedFolder.toString())
    }
    FolderDialog {
        id: dataDialog
        title: "Choose a prepared game folder (or destination data folder)"
        onAccepted: {
            app.useDataFolder(selectedFolder.toString())
            page.dataMessage = app.prepared ? "" : "No prepared game there yet: preparing puts it in this folder."
        }
    }

    Popup {
        id: onlineFirst
        anchors.centerIn: Overlay.overlay
        width: Math.min(560, Overlay.overlay ? Overlay.overlay.width - 48 : 560)
        modal: true
        padding: 24
        closePolicy: Popup.CloseOnEscape
        onClosed: app.cancelSetup()
        Connections {
            target: app
            function onChanged() {
                const asking = app.setupStep === "askingOnline"
                if (asking && !onlineFirst.opened) onlineFirst.open()
                else if (!asking && onlineFirst.opened) onlineFirst.close()
            }
        }
        background: Rectangle {
            radius: 24
            gradient: Gradient { GradientStop { position: 0; color: Theme.dusk } GradientStop { position: 1; color: Theme.night } }
            border.color: Theme.glassBorder
        }
        contentItem: ColumnLayout {
            spacing: 14
            InkText { text: "Play online?"; kind: "title" }
            InkText {
                text: "Online play on GRID0+ needs patches compiled into the game. Sign in now and they're downloaded before the recompile, so it only happens once."
                kind: "secondary"
                Layout.fillWidth: true
            }
            SignInCard { Layout.fillWidth: true }
            InkText { visible: app.online.error !== ""; text: app.online.error; color: Theme.orange; Layout.fillWidth: true }
            RowLayout {
                Layout.fillWidth: true
                InkButton { text: "Cancel"; onClicked: app.cancelSetup() }
                Item { Layout.fillWidth: true }
                InkButton { text: "Set Up Without Online"; onClicked: app.prepareOffline() }
            }
        }
    }
}
