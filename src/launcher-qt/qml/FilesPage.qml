// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

// Setting the game up: the dumps and keys to start from, where it goes, then extracting and recompiling it. Once it
// is ready, where it is and what can be done with it
PageScroll {
    id: page
    Dialog {
        id: confirmSupportLogs
        anchors.centerIn: parent
        title: qsTr("Send logs to LinkSol support?")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: app.uploadSupportLogs()
        contentItem: InkText {
            width: 360
            wrapMode: Text.WordWrap
            text: qsTr("Send the selected game's latest diagnostic logs with your LinkSol username. Logs may include local paths and system information.")
        }
    }
    readonly property var prep: app.preparer
    readonly property bool downloading: app.setupStep === "downloadingPatches"
    readonly property bool showProgress: prep.running || prep.phase !== "idle" || downloading
    // the slider's four levels, in its order: 0 is the recompile's fastest and the game's slowest, 3 the opposite
    readonly property var optimizationWords: [
        QT_TR_NOOP("the fastest recompile, the slowest game"),
        QT_TR_NOOP("a quick recompile with some optimization"),
        QT_TR_NOOP("a balanced recompile and game"),
        QT_TR_NOOP("the fastest game, the slowest recompile")
    ]

    Hero {
        title: app.prepared ? qsTr("%1 is ready").arg(app.gameName) : qsTr("Set up %1").arg(app.gameName)
        subtitle: app.prepared ? qsTr("Recompiled for this PC, from your own copy of the game.")
                               : app.raiders ? qsTr("Choose a decrypted folder or NUP package. No encryption keys are needed.")
                               : qsTr("inkypaint turns your copy of the game into an app for this PC. You need the game, its 12.0.1 update and your console's keys.")
        glyph: "▤"
    }

    // ---- the recompiler's level for the game's code, which the next prepare or recompile takes
    GlassCard {
        visible: !page.showProgress
        Layout.fillWidth: true
        ColumnLayout {
            width: parent.width
            spacing: 10
            InkText { text: qsTr("Recompile optimization"); kind: "headline" }
            InkText {
                text: qsTr("How hard the recompiler works on the game's code. A higher level takes longer to recompile and makes the game faster. The level applies when the game is recompiled next.")
                kind: "secondary"
                Layout.fillWidth: true
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 14
                InkText { text: qsTr("Faster recompile"); kind: "caption" }
                InkSlider {
                    objectName: "recompileOptimization"
                    Layout.fillWidth: true
                    from: 0
                    to: 3
                    stepSize: 1
                    value: app.recompileOptimization
                    enabled: app.setupStep === "idle" && !app.playing && !app.recompileProfileTiers
                    opacity: app.recompileProfileTiers ? 0.4 : 1
                    Accessible.name: qsTr("Recompile optimization")
                    onMoved: app.recompileOptimization = value
                }
                InkText { text: qsTr("Faster game"); kind: "caption" }
            }
            Item { // the track's labels, each under its step
                Layout.fillWidth: true
                implicitHeight: 16
                Repeater {
                    model: ["O0", "O1", "O2", "O3"]
                    Text {
                        required property string modelData
                        required property int index
                        text: modelData
                        color: Theme.secondary
                        font.family: Theme.family
                        font.pixelSize: 12
                        x: Math.max(0, Math.min(parent.width - width, 11 + index * (parent.width - 22) / 3 - width / 2))
                    }
                }
            }
            InkText { text: "O" + app.recompileOptimization + ": " + qsTr(page.optimizationWords[app.recompileOptimization]) }
            RowLayout {
                Layout.fillWidth: true
                spacing: 14
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    spacing: 2
                    InkText { text: qsTr("Profile-guided AOT tiers"); font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                    InkText {
                        text: qsTr("At O2 with a layout profile, compiles the functions the profile ranks first at O2 and the rest at O1, so the recompile ends sooner.")
                        kind: "caption"
                        Layout.fillWidth: true
                    }
                }
                InkSwitch {
                    objectName: "recompileProfileTiers"
                    checked: app.recompileProfileTiers
                    enabled: app.setupStep === "idle" && !app.playing
                    Accessible.name: qsTr("Profile-guided AOT tiers")
                    onToggled: app.recompileProfileTiers = checked
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 14
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    spacing: 2
                    InkText { text: qsTr("Measured branch profiles"); font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                    InkText {
                        text: qsTr("Uses the branch counts that match this build, so LLVM favors the paths the game takes. Off compiles without the weights.")
                        kind: "caption"
                        Layout.fillWidth: true
                    }
                }
                InkSwitch {
                    objectName: "recompileBranchProfiles"
                    checked: app.recompileBranchProfiles
                    enabled: app.setupStep === "idle" && !app.playing
                    Accessible.name: qsTr("Measured branch profiles")
                    onToggled: app.recompileBranchProfiles = checked
                }
            }
        }
    }

    // ---- setup
    ColumnLayout {
        visible: !page.showProgress && !app.prepared
        Layout.fillWidth: true
        spacing: 14

        GlassCard {
            visible: app.raiders
            Layout.fillWidth: true
            ColumnLayout {
                width: parent.width
                InkText { text: qsTr("Decrypted game files"); kind: "title" }
                InkText { text: app.sourcePackage || app.sourceFolder || "Select a .nup file or the folder containing exefs/main and romfs."; kind: "secondary"; Layout.fillWidth: true }
                InkButton { text: qsTr("Choose Raiders Folder…"); onClicked: decryptedDialog.open() }
                InkButton { text: qsTr("Choose NUP…"); onClicked: nupDialog.open() }
                InkText { text: qsTr("NUP files are verified and extracted before compiling. Keep space for the extracted game as well as the package."); kind: "caption"; Layout.fillWidth: true }
            }
        }
        DropArea { // files or folders dropped anywhere on the steps
            visible: !app.raiders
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
                            InkText { text: qsTr("The game"); kind: "title" } }
                        FileRow { title: "Splatoon 3"; hint: qsTr("The base game's NSP (0100C2500FC20000)"); path: app.sources.base; onChoose: page.pick("base") }
                        FileRow { title: qsTr("Update 12.0.1"); hint: qsTr("The update's NSP (0100C2500FC20800, v2883584)"); path: app.sources.update; onChoose: page.pick("update") }
                    }
                }
                GlassCard {
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 14
                        RowLayout { spacing: 12
                            StepBadge { number: 2; done: app.sources.prodKeys !== "" }
                            InkText { text: qsTr("Your keys"); kind: "title" } }
                        FileRow { title: "prod.keys"; hint: qsTr("Dumped from your console"); path: app.sources.prodKeys; onChoose: page.pick("prodKeys") }
                        FileRow { title: "title.keys"; hint: qsTr("Optional"); path: app.sources.titleKeys; onChoose: page.pick("titleKeys") }
                    }
                }
                GlassCard {
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 10
                        RowLayout { spacing: 12
                            StepBadge { number: 3; done: true }
                            InkText { text: qsTr("Where it goes"); kind: "title" } }
                        RowLayout {
                            Layout.fillWidth: true
                            InkText { text: "📁  " + app.dataFolder; font.family: Theme.mono; elide: Text.ElideMiddle; wrapMode: Text.NoWrap; Layout.fillWidth: true }
                            InkButton { text: qsTr("Change…"); onClicked: dataDialog.open() }
                        }
                        InkText { text: app.spaceLine; kind: "caption" }
                    }
                }
            }
        }
        Row {
            spacing: 12
            InkButton {
                prominent: true
                large: true
                text: qsTr("Prepare %1").arg(app.gameName)
                iconText: "✦"
                enabled: ((!app.raiders && app.sources.complete) || app.extracted || (app.raiders && app.sourcePackage !== "")) && app.setupStep === "idle"
                onClicked: app.requestPrepare()
            }
            InkButton { visible: !app.raiders; text: qsTr("Find in a Folder…"); anchors.verticalCenter: parent.verticalCenter; onClicked: scanDialog.open() }
        }
        InkText { text: app.raiders ? "The first compile can take a long time. Progress and compiler details appear here once it starts." : "Most of an hour on a typical PC, and 13 GB of disk. The PC stays usable meanwhile. Drop the files here, or a folder that holds them."; kind: "caption"; Layout.fillWidth: true }
        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.glassBorder; Layout.topMargin: 6; Layout.bottomMargin: 6 }
        InkText { text: qsTr("Prepared the game already?"); kind: "headline" }
        InkText { text: qsTr("Choose its data folder to play it from here."); kind: "secondary"; Layout.fillWidth: true }
        InkButton { text: qsTr("Use an Existing Data Folder…"); onClicked: dataDialog.open() }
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
                            text: page.downloading ? qsTr("Getting LinkSol's patches") : qsTr(({ idle: QT_TR_NOOP("Getting ready"), extracting: QT_TR_NOOP("Extracting the game"), recompiling: QT_TR_NOOP("Recompiling for this PC"),
                                     installingDlc: QT_TR_NOOP("Installing optional DLC"), done: QT_TR_NOOP("All done"), failed: QT_TR_NOOP("Preparing stopped") })[prep.phase] || "")
                        }
                        InkText {
                            text: page.downloading ? qsTr("Downloading them first, so the game is compiled with them once.") : prep.detail
                            kind: "secondary"
                            Layout.fillWidth: true
                        }
                    }
                    BusyIndicator { visible: page.downloading; running: visible; implicitWidth: 28; implicitHeight: 28 }
                    BusyIndicator {
                        visible: prep.running && (prep.fraction <= 0 || prep.fraction >= 1)
                        running: visible
                        implicitWidth: 28
                        implicitHeight: 28
                    }
                    InkText {
                        visible: prep.running && prep.fraction > 0 && prep.fraction < 1
                        text: (Math.floor(prep.fraction * 10000) / 100).toFixed(2) + "%"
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
                    text: qsTr("Started %1. You can leave this running.").arg(prep.started)
                    kind: "caption"
                }
                InkText { visible: prep.phase === "failed"; text: prep.failure; color: Theme.orange; Layout.fillWidth: true }
                RowLayout {
                    Layout.fillWidth: true
                    InkButton { visible: prep.running; text: qsTr("Stop"); onClicked: prep.cancel() }
                    InkButton {
                        visible: prep.phase === "done"
                        prominent: true
                        tint: Theme.lime
                        text: qsTr("Play %1").arg(app.gameName)

                        iconText: "▶"
                        onClicked: { prep.reset(); app.refresh(); app.pane = "play" }
                    }
                    InkButton { visible: prep.phase === "failed"; prominent: true; text: qsTr("Try Again"); onClicked: prep.installingDlc ? prep.retryDlc() : app.prepare() }
                    InkButton { visible: prep.phase === "failed"; text: qsTr("Back"); onClicked: prep.reset() }
                    Item { Layout.fillWidth: true }
                    InkButton { text: details.visible ? qsTr("Hide Details") : qsTr("Details"); onClicked: details.visible = !details.visible }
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
                InkText { text: qsTr("Recompile"); kind: "headline" }
                InkText {
                    text: qsTr("After an update of inkypaint that changes how games are translated, the game is recompiled from its extraction.")
                    kind: "secondary"
                    Layout.fillWidth: true
                }
                Row {
                    spacing: 10
                    InkButton { text: qsTr("Recompile…"); enabled: app.extracted && app.setupStep === "idle"; onClicked: app.askRecompile(true) }
                    InkButton { text: qsTr("Use Another Data Folder…"); onClicked: dataDialog.open() }
                }
            }
        }
        GlassCard {
            Layout.fillWidth: true
            tint: Theme.lime
            ColumnLayout {
                width: parent.width
                spacing: 12
                RowLayout { InkText { text: qsTr("Game"); kind: "secondary"; Layout.preferredWidth: 110 } InkText { text: app.gameName + " " + app.gameVersion } }
                RowLayout {
                    Layout.fillWidth: true
                    InkText { text: qsTr("Data folder"); kind: "secondary"; Layout.preferredWidth: 110 }
                    InkText { text: app.dataFolder; font.family: Theme.mono; elide: Text.ElideMiddle; wrapMode: Text.NoWrap; Layout.fillWidth: true }
                }
                Row {
                    spacing: 10
                    InkButton { text: Qt.platform.os === "windows" ? "Show in Explorer" : "Show in Files"; onClicked: app.revealGameFolder() }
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
                    visible: !app.online.signedIn
                    text: qsTr("Sign in to LinkSol to send logs.")
                    kind: "caption"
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
    GlassCard {
        visible: app.prepared && !page.showProgress
        Layout.fillWidth: true
        ColumnLayout {
            width: parent.width
            spacing: 12
            InkText { text: qsTr("DLC (optional)"); kind: "headline" }
            InkText { text: qsTr("Install your own Expansion Pass DLC packages, several at once if you like. No recompile needed. The base game works without them. DLC gameplay is untested."); kind: "secondary"; Layout.fillWidth: true }
            FileRow { title: "prod.keys"; hint: qsTr("Choose your keys if they are not already available"); path: app.sources.prodKeys; onChoose: page.pick("prodKeys") }
            FileRow { title: "title.keys"; hint: qsTr("Optional; needed for packages that use title keys"); path: app.sources.titleKeys; onChoose: page.pick("titleKeys") }
            InkButton { text: qsTr("Install DLC…"); enabled: !app.playing && app.setupStep === "idle"; onClicked: dlcDialog.open() }
        }
    }
    FileDialog {
        id: dlcDialog
        title: qsTr("Choose DLC packages")
        fileMode: FileDialog.OpenFiles
        nameFilters: [qsTr("Switch packages (*.nsp *.dnsp *.xci *.dxci)"), qsTr("All files (*)")]
        onAccepted: app.installDlcs(selectedFiles.map(function(f) { return f.toString() }))
    }
    property string slot: ""
    function pick(which) { slot = which; fileDialog.open() }

    FileDialog {
        id: fileDialog
        title: qsTr("Choose a file")
        nameFilters: page.slot === "base" || page.slot === "update" ? ["Switch packages (*.nsp)", qsTr("All files (*)")]
                   : [qsTr("Keys (*.keys)"), qsTr("All files (*)")]
        onAccepted: app.sources.setSlot(page.slot, selectedFile.toString())
    }
    FolderDialog {
        id: decryptedDialog
        title: qsTr("Choose the decrypted Raiders folder")
        onAccepted: page.dataMessage = app.useDecryptedFolder(selectedFolder.toString()) ? "" : qsTr("That folder must contain exefs/main and romfs.")
    }
    FileDialog {
        id: nupDialog
        title: qsTr("Choose a decrypted Raiders NUP")
        nameFilters: [qsTr("NX Packages (*.nup *.NUP)")]
        onAccepted: page.dataMessage = app.useNupFile(selectedFile.toString()) ? "" : qsTr("Choose a readable NUP v1 file. Full validation runs when you prepare the game.")
    }
    FolderDialog {
        id: scanDialog
        title: qsTr("Choose the folder that holds the game and the keys")
        onAccepted: app.sources.scan(selectedFolder.toString())
    }
    FolderDialog {
        id: dataDialog
        title: qsTr("Choose a data folder")
        onAccepted: {
            app.useDataFolder(selectedFolder.toString())
            page.dataMessage = app.prepared ? "" : qsTr("No prepared game there yet: preparing puts it in this folder.")
        }
    }

    // ---- before setting up: play online? Signed in, LinkSol's patches are downloaded first and compiled in with the
    // game, instead of a second recompile after signing in later
    Popup {
        id: onlineFirst
        anchors.centerIn: Overlay.overlay
        width: Math.min(560, Overlay.overlay ? Overlay.overlay.width - 48 : 560)
        modal: true
        padding: 24
        closePolicy: Popup.CloseOnEscape
        onClosed: app.cancelSetup()
        // opened and closed by the question's state (a binding on visible wouldn't survive Escape)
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
            InkText { text: qsTr("Play online?"); kind: "title" }
            InkText {
                text: qsTr("Online play on LinkSol needs patches compiled into the game. Sign in now and they're downloaded before the recompile, so it only happens once. Without them, adding online later means recompiling again.")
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
