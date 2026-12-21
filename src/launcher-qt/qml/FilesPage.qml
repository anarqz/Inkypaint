// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

PageScroll {
    id: page
    Popup {
        id: confirmSupportLogs
        anchors.centerIn: Overlay.overlay
        width: Math.min(420, Overlay.overlay ? Overlay.overlay.width - 32 : 420)
        padding: 20
        modal: true
        focus: true
        onOpened: cancelSupportLogs.forceActiveFocus()
        background: HudPlate { fill: Theme.panel; cut: 16 }
        contentItem: ColumnLayout {
            spacing: 12
            InkText { text: qsTr("Send logs to LinkSol support?"); kind: "ink"; inkSize: 20; Layout.fillWidth: true }
            InkText {
                text: qsTr("Send the latest diagnostic log with your LinkSol username. Logs may include local paths and system information.")
                kind: "secondary"
                Layout.fillWidth: true
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                InkButton { id: cancelSupportLogs; text: qsTr("Cancel"); onClicked: confirmSupportLogs.close() }
                InkButton {
                    text: qsTr("Send Logs")
                    prominent: true
                    tint: Theme.orange
                    onClicked: {
                        confirmSupportLogs.close()
                        app.uploadSupportLogs()
                    }
                }
            }
        }
    }

    readonly property var prep: app.preparer
    readonly property bool downloading: app.setupStep === "downloadingPatches"
    readonly property bool showProgress: prep.running || prep.phase !== "idle" || downloading
    readonly property string osLabel: Qt.platform.os === "windows" ? "Windows" : Qt.platform.os === "osx" ? "macOS" : "Linux"
    property bool updatingFiles: false

    Hero {
        title: (app.prepared && !page.updatingFiles) ? qsTr("%1 is ready").arg(app.gameName)
             : (page.updatingFiles ? qsTr("Update %1").arg(app.gameName) : qsTr("Set up %1").arg(app.gameName))
        subtitle: (app.prepared && !page.updatingFiles)
                ? qsTr("Prepared for %1 x86-64 + Vulkan (nxnative).").arg(page.osLabel)
                : qsTr("Point to an existing prepared folder, or compile directly from your Splatoon 3 base NSP, 12.0.1 (or 11.3.0) update NSP, and prod.keys.")
        iconName: "files"
        ink: Theme.orange
    }

    Banner {
        visible: !app.toolchainReady
        text: app.toolchainStatus
        Layout.fillWidth: true
    }

    // A build LinkSol does not support: it starts offline until it is set up again from 12.0.1 or 11.3.0
    Banner {
        visible: app.unsupportedBuild !== ""
        text: app.unsupportedBuild
        Layout.fillWidth: true
    }

    // extract/damaged-files.txt: the install was extracted with files that failed the hash check (Continue Anyway)
    Banner {
        visible: app.damagedInstall > 0
        text: qsTr("This install has %1 damaged files from the hash check. If the game crashes or shows wrong pictures, they are the most likely cause. Prepare again from a good copy of the NSP to clear this.").arg(app.damagedInstall)
        Layout.fillWidth: true
    }

    // ---- setup
    ColumnLayout {
        visible: !page.showProgress && (!app.prepared || page.updatingFiles)
        Layout.fillWidth: true
        spacing: 14

        DropArea {
            Layout.fillWidth: true
            implicitHeight: steps.implicitHeight
            onDropped: (drop) => { for (const u of drop.urls) app.sources.take(u.toString()) }
            GridLayout {
                id: steps
                width: parent.width
                columns: width >= 680 ? 2 : 1
                columnSpacing: 14
                rowSpacing: 14
                HudCard {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    tint: Theme.orange
                    ColumnLayout {
                        width: parent.width
                        spacing: 14
                        RowLayout { spacing: 12
                            StepBadge { number: 1; color: Theme.orange; done: app.sources.base !== "" && app.sources.update !== "" }
                            InkText { text: qsTr("Game files"); kind: "ink"; inkSize: 19 } }
                        FileRow { title: "Splatoon 3"; hint: qsTr("The base game's NSP (0100C2500FC20000)"); path: app.sources.base; onChoose: page.pick("base") }
                        FileRow { title: qsTr("Update 12.0.1"); hint: qsTr("The update's NSP (0100C2500FC20800, v2883584 or v2752512)"); path: app.sources.update; onChoose: page.pick("update") }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            FileRow {
                                Layout.fillWidth: true
                                title: qsTr("DLC (Optional)")
                                hint: qsTr("Expansion Pass / Side Order / Inkopolis NSP(s)")
                                path: app.sources.dlcSummary
                                onChoose: page.pick("dlc")
                            }
                            InkButton {
                                visible: app.sources.dlcs.length > 0
                                text: qsTr("Clear")
                                onClicked: app.sources.clearDlcs()
                            }
                        }
                    }
                }
                HudCard {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 14
                        RowLayout { spacing: 12
                            StepBadge { number: 2; done: app.sources.prodKeys !== "" }
                            InkText { text: qsTr("Keys"); kind: "ink"; inkSize: 19 } }
                        FileRow { title: "prod.keys"; hint: qsTr("Dumped from your console"); path: app.sources.prodKeys; onChoose: page.pick("prodKeys") }
                        FileRow { title: "title.keys"; hint: qsTr("Optional"); path: app.sources.titleKeys; onChoose: page.pick("titleKeys") }
                    }
                }
                HudCard {
                    Layout.fillWidth: true
                    Layout.columnSpan: steps.columns
                    ColumnLayout {
                        width: parent.width
                        spacing: 10
                        RowLayout { spacing: 12
                            StepBadge { number: 3; done: true }
                            InkText { text: qsTr("Destination"); kind: "ink"; inkSize: 19 } }
                        RowLayout {
                            Layout.fillWidth: true
                            InkText { text: app.dataFolder; font.family: Theme.mono; elide: Text.ElideMiddle; wrapMode: Text.NoWrap; Layout.fillWidth: true }
                            InkButton { text: qsTr("Change…"); onClicked: dataDialog.open() }
                        }
                        InkText { text: app.spaceLine + "  " + app.toolchainStatus; kind: "caption"; Layout.fillWidth: true }
                    }
                }
            }
        }
        HudCard {
            Layout.fillWidth: true
            tint: Theme.orange
            ColumnLayout {
                width: parent.width
                spacing: 10
                Flow {
                    Layout.fillWidth: true
                    spacing: 10
                    InkButton {
                        prominent: true
                        large: true
                        tint: Theme.orange
                        font.family: Theme.displayFamily
                        text: page.updatingFiles ? qsTr("Update & Recompile %1").arg(app.gameName) : qsTr("Prepare %1").arg(app.gameName)
                        iconName: "files"
                        enabled: (page.updatingFiles ? app.sources.complete : (app.sources.complete || app.extracted)) && app.toolchainReady && app.setupStep === "idle"
                        onClicked: { page.updatingFiles = false; app.requestPrepare() }
                    }
                    InkButton { text: qsTr("Find in a Folder…"); onClicked: scanDialog.open() }
                    InkButton { visible: page.updatingFiles; text: qsTr("Back"); onClicked: page.updatingFiles = false }
                }
                InkText {
                    text: qsTr("Drop NSPs and keys onto the file list or pick a folder.") + " " + app.toolchainStatus
                    kind: "caption"
                    Layout.fillWidth: true
                }
            }
        }
        HudCard {
            Layout.fillWidth: true
            heading: qsTr("Use a prepared build")
            ColumnLayout {
                width: parent.width
                spacing: 10
                InkText { text: qsTr("Choose your existing 0100C2500FC20000-work folder or let Inkypaint detect it."); kind: "secondary"; Layout.fillWidth: true }
                Flow {
                    Layout.fillWidth: true
                    spacing: 10
                    InkButton { text: qsTr("Use Prepared Folder…"); onClicked: dataDialog.open() }
                    InkButton { text: qsTr("Auto-Detect Local Copy"); onClicked: { app.autoFindLocalGame(); page.autoDetectFailed = !app.prepared; page.folderNeedsSetup = false } }
                }
                InkText {
                    visible: page.dataMessage !== ""
                    text: page.dataMessage
                    color: Theme.orange
                    Layout.fillWidth: true
                }
            }
        }
    }

    // ---- preparing
    ColumnLayout {
        visible: page.showProgress
        Layout.fillWidth: true
        spacing: 14
        HudCard {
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
                            kind: "ink"
                            inkSize: 20
                            Layout.fillWidth: true
                            text: page.downloading ? qsTr("Getting LinkSol's patches") : ({ idle: qsTr("Getting ready"), extracting: qsTr("Extracting game files"), recompiling: qsTr("Compiling for %1 x86-64").arg(page.osLabel),
                                     done: qsTr("All done"), failed: qsTr("Preparing stopped") })[prep.phase]
                        }
                        InkText {
                            text: page.downloading ? qsTr("Downloading them first, so the game is compiled with them once.") : prep.detail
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
                    background: Rectangle { implicitHeight: 8; radius: 2; color: Theme.night; border.color: Theme.rim }
                    contentItem: Item {
                        Rectangle { width: parent.width * prep.fraction; height: parent.height; radius: 2; color: Theme.lime }
                    }
                }
                InkText {
                    visible: prep.running && prep.started !== ""
                    text: qsTr("Started %1. You can leave this running.").arg(prep.started)
                    kind: "caption"
                }
                InkText { visible: prep.phase === "failed"; text: prep.failure; color: Theme.orange; Layout.fillWidth: true }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    InkButton { visible: prep.running; text: qsTr("Stop"); onClicked: prep.cancel() }
                    InkButton {
                        visible: prep.phase === "done"
                        prominent: true
                        tint: Theme.lime
                        text: qsTr("Play %1").arg(app.gameName)
                        iconName: "play"
                        onClicked: { prep.reset(); app.refresh(); app.pane = "play" }
                    }
                    InkButton { visible: prep.phase === "failed"; prominent: true; text: qsTr("Try Again"); onClicked: app.prepare() }
                    InkButton { visible: prep.phase === "failed" && prep.damagedCount > 0; text: qsTr("Continue Anyway…"); onClicked: app.showDamagedAsk() }
                    InkButton { visible: prep.phase === "failed"; text: qsTr("Back"); onClicked: prep.reset() }
                    InkButton { text: details.visible ? qsTr("Hide Details") : qsTr("Details"); onClicked: details.visible = !details.visible }
                    InkButton {
                        visible: details.visible
                        enabled: logView.text.length > 0
                        text: logView.selectedText.length ? qsTr("Copy Selection") : qsTr("Copy Log")
                        onClicked: app.online.copy(logView.selectedText || logView.text)
                    }
                }
            }
        }
        HudPlate {
            id: details
            visible: false
            Layout.fillWidth: true
            Layout.preferredHeight: 240
            fill: Theme.night
            RecompileLog {
                id: logView
                anchors.fill: parent
                anchors.margins: 12
                lines: prep.log
            }
        }
    }

    // ---- ready
    ColumnLayout {
        visible: !page.showProgress && app.prepared && !page.updatingFiles
        Layout.fillWidth: true
        spacing: 14
        HudCard {
            Layout.fillWidth: true
            heading: qsTr("Recompile")
            tint: Theme.orange
            ColumnLayout {
                width: parent.width
                spacing: 10
                InkText {
                    text: qsTr("Rebuild the native x86-64 AOT + Vulkan executable from your extracted files (for example, after downloading LinkSol patches), or upgrade to a newer game update NSP.")
                    kind: "secondary"
                    Layout.fillWidth: true
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 10
                    InkButton {
                        text: qsTr("Recompile…")
                        prominent: true
                        tint: Theme.orange
                        enabled: app.extracted && app.toolchainReady && app.setupStep === "idle"
                        onClicked: app.askRecompile(false)
                    }
                    InkButton {
                        text: qsTr("Update Game Version…")
                        enabled: app.toolchainReady && app.setupStep === "idle"
                        onClicked: page.updatingFiles = true
                    }
                    InkButton { text: qsTr("Use Another Folder…"); onClicked: dataDialog.open() }
                }
                InkText { text: app.toolchainStatus; kind: "caption"; Layout.fillWidth: true }
            }
        }
        HudCard {
            Layout.fillWidth: true
            tint: Theme.lime
            heading: qsTr("Installed game")
            ColumnLayout {
                width: parent.width
                spacing: 12
                RowLayout {
                    Layout.fillWidth: true
                    InkText { text: qsTr("Build"); kind: "secondary"; Layout.preferredWidth: 92 }
                    InkText { text: app.gameVersion + " · nxnative Vulkan"; Layout.fillWidth: true }
                }
                RowLayout {
                    Layout.fillWidth: true
                    InkText { text: qsTr("Game folder"); kind: "secondary"; Layout.preferredWidth: 92 }
                    InkText { text: app.dataFolder; font.family: Theme.mono; elide: Text.ElideMiddle; wrapMode: Text.NoWrap; Layout.fillWidth: true }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 10
                    InkButton { text: Qt.platform.os === "windows" ? qsTr("Show in Explorer") : qsTr("Show in Files"); onClicked: app.revealGameFolder() }
                    InkButton { text: qsTr("Show Game Log"); onClicked: app.revealGameLog() }
                    InkButton { text: qsTr("Show Save Location"); onClicked: app.revealSaveLocation() }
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
                    text: qsTr("Send Logs to LinkSol Support…")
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

    property bool autoDetectFailed: false
    property bool folderNeedsSetup: false
    readonly property string dataMessage: autoDetectFailed ? qsTr("Couldn't auto-detect a prepared folder. Choose it manually.")
        : folderNeedsSetup ? qsTr("No prepared game there yet: preparing puts it in this folder.") : ""
    property string slot: ""
    function pick(which) { slot = which; fileDialog.open() }

    FileDialog {
        options: FileDialog.DontUseNativeDialog
        acceptLabel: qsTr("Open")
        rejectLabel: qsTr("Cancel")
        id: fileDialog
        title: qsTr("Choose a file")
        nameFilters: page.slot === "base" || page.slot === "update" || page.slot === "dlc" ? [qsTr("Switch packages (*.nsp *.nsz *.xci)"), qsTr("All files (*)")]
                   : [qsTr("Keys (*.keys)"), qsTr("All files (*)")]
        onAccepted: app.sources.setSlot(page.slot, selectedFile.toString())
    }
    FolderDialog {
        options: FolderDialog.DontUseNativeDialog
        acceptLabel: qsTr("Open")
        rejectLabel: qsTr("Cancel")
        id: scanDialog
        title: qsTr("Choose the folder that holds the game NSPs and prod.keys")
        onAccepted: app.sources.scan(selectedFolder.toString())
    }
    FolderDialog {
        options: FolderDialog.DontUseNativeDialog
        acceptLabel: qsTr("Open")
        rejectLabel: qsTr("Cancel")
        id: dataDialog
        title: qsTr("Choose a prepared game folder (or destination data folder)")
        onAccepted: {
            app.useDataFolder(selectedFolder.toString())
            page.autoDetectFailed = false
            page.folderNeedsSetup = !app.prepared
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
        background: HudPlate { fill: Theme.panel; cut: 16 }
        contentItem: ColumnLayout {
            spacing: 14
            InkText { text: qsTr("Play online?"); kind: "ink"; inkSize: 22 }
            InkText {
                text: qsTr("Online play on LinkSol needs patches compiled into the game. Sign in now and they're downloaded before the recompile, so it only happens once.")
                kind: "secondary"
                Layout.fillWidth: true
            }
            SignInCard { Layout.fillWidth: true }
            InkText { visible: app.online.error !== ""; text: app.online.error; color: Theme.orange; Layout.fillWidth: true }
            RowLayout {
                Layout.fillWidth: true
                InkButton { text: qsTr("Cancel"); onClicked: app.cancelSetup() }
                Item { Layout.fillWidth: true }
                InkButton { text: qsTr("Set Up Without Online"); onClicked: app.prepareOffline() }
            }
        }
    }
}
