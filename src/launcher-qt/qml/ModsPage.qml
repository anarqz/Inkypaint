// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

// The game's mods: adding one from a folder or an archive, turning each on or off, removing it. Files (romfs/) apply
// the next time the game starts; code (exefs/) takes a recompile, which the page offers when it is due
PageScroll {
    id: page
    readonly property var mods: app.mods
    cornerInk: Theme.lime
    cornerSplat: "burst"
    cornerAngle: -30

    readonly property bool showing: app.pane === "mods"
    onShowingChanged: if (showing) mods.refresh()

    Hero {
        title: qsTr("Mods")
        subtitle: qsTr("Files that change the game's models, textures, text or sounds work right away: no recompile. Mods that change the game's code need one.")
        glyph: "✚"
        ink: Theme.lime
        angle: -12
    }
    Banner { visible: mods.error !== ""; text: mods.error; dismissable: true; onDismissed: mods.dismiss(); Layout.fillWidth: true }
    Banner {
        visible: mods.notice !== "" && mods.error === ""
        text: mods.notice
        glyph: "✔"
        tint: Theme.lime
        dismissable: true
        onDismissed: mods.dismiss()
        Layout.fillWidth: true
    }

    // ---- code mods changed since the game was compiled
    GlassCard {
        visible: mods.needsRecompile
        Layout.fillWidth: true
        tint: Theme.lime
        RowLayout {
            width: parent.width
            spacing: 14
            Text { text: "🔨"; color: Theme.lime; font.pixelSize: 22; Layout.preferredWidth: 32 }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3
                InkText { text: qsTr("Recompile for the code mods"); kind: "headline" }
                InkText {
                    text: app.preparer.running ? qsTr("Recompiling…")
                        : qsTr("Recompile to apply your code mod changes. Until then, the game uses the previously compiled code.")
                    kind: "secondary"
                    Layout.fillWidth: true
                }
            }
            InkButton {
                prominent: true
                tint: Theme.lime
                text: qsTr("Recompile Now")
                enabled: !app.preparer.running && !app.playing && app.setupStep === "idle"
                onClicked: app.askRecompile()
            }
        }
    }

    // ---- adding
    DropArea {
        Layout.fillWidth: true
        implicitHeight: addCard.implicitHeight
        onDropped: (drop) => { for (const u of drop.urls) mods.add(u.toString()) }
        GlassCard {
            id: addCard
            width: parent.width
            tint: parent.containsDrag ? Theme.lime : "transparent"
            ColumnLayout {
                width: parent.width
                spacing: 12
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    InkButton { prominent: true; text: qsTr("Add Mod Folder…"); iconText: "✚"; enabled: !mods.busy && !app.playing; onClicked: folderDialog.open() }
                    InkButton { text: qsTr("Add Archive…"); enabled: !mods.busy && !app.playing; onClicked: archiveDialog.open() }
                    Item { Layout.fillWidth: true }
                    BusyIndicator { visible: mods.busy; running: visible; implicitWidth: 28; implicitHeight: 28 }
                    InkButton { text: qsTr("Show Mods Folder"); onClicked: mods.reveal() }
                }
                InkText {
                    text: mods.busy ? qsTr("Adding the mod…")
                        : qsTr("Or drop a mod here. inkypaint finds its romfs and exefs folders inside, including atmosphere/contents/%1. For SD bundles, add the whole folder or archive containing atmosphere and its companion folders. Mods load in name order: where two change the same file, the later one wins.").arg(app.gameIndex === 1 ? "0400380020056000" : "0100C2500FC20000")

                    kind: "caption"
                    Layout.fillWidth: true
                }
                InkText { visible: app.playing; text: qsTr("Changes apply the next time the game starts."); kind: "caption" }
            }
        }
    }

    // ---- the mods
    GlassCard {
        Layout.fillWidth: true
        ColumnLayout {
            width: parent.width
            spacing: 12
            InkText { text: qsTr("Installed"); kind: "headline" }
            ColumnLayout {
                visible: mods.mods.length === 0
                Layout.fillWidth: true
                Layout.topMargin: 10
                Layout.bottomMargin: 10
                InkText { text: qsTr("No mods yet"); kind: "headline"; Layout.alignment: Qt.AlignHCenter }
                InkText { text: qsTr("Add a folder or an archive above."); kind: "secondary"; Layout.alignment: Qt.AlignHCenter }
            }
            Repeater {
                model: mods.mods
                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 14
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        InkText { text: modelData.name; kind: "headline"; elide: Text.ElideRight; wrapMode: Text.NoWrap; Layout.fillWidth: true }
                        InkText {
                            kind: "caption"
                            Layout.fillWidth: true
                            text: modelData.issue ? modelData.issue : modelData.sdmc ? (modelData.code ? qsTr("Code and SD-card data: the code takes a recompile") : qsTr("SD-card data: no recompile needed")) : modelData.code && modelData.romfs ? qsTr("Files and code: the code takes a recompile")
                                : modelData.code ? qsTr("Code: takes a recompile")
                                : modelData.romfs ? qsTr("Files: no recompile needed")
                                : (modelData.issue || qsTr("No supported romfs/exefs files. Re-add the original mod folder or archive."))
                        }
                    }
                    InkSwitch { checked: modelData.on; enabled: !app.playing; onToggled: mods.setOn(modelData.name, checked) }
                    InkButton { text: qsTr("Remove"); destructive: true; enabled: !app.playing && !mods.busy
                        onClicked: { removeDialog.name = modelData.name; removeDialog.open() } }
                }
            }
        }
    }

    GlassCard {
        visible: !app.raiders
        Layout.fillWidth: true
        ColumnLayout {
            width: parent.width
            spacing: 10
            InkText { text: qsTr("Coxxs’ Patches"); kind: "headline" }
            InkText {
                text: qsTr("For Splatoon 3 11.3.0. Patches may cause issues online. Recompile once to prepare the game. After that, restart the game to apply any changes. If selected patches write to the same location, the later patch takes priority.")
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }
            RowLayout {
                InkButton {
                    text: qsTr("Get Patch File…")
                    onClicked: Qt.openUrlExternally("https://github.com/Coxxs/public-pchtxt/blob/main/SPL3_PUBLIC_11.3.0.pchtxt")
                }
                InkButton {
                    text: qsTr("Import Patch File…")
                    enabled: !app.playing && !app.preparer.running
                    onClicked: coxxDialog.open()
                }
                InkButton {
                    text: qsTr("Prepare Patch Support")
                    enabled: mods.coxxNeedsPreparation && !app.playing && !app.preparer.running && app.setupStep === "idle"
                    onClicked: app.askRecompile()
                }
            }
            Repeater {
                model: mods.coxxPatches
                delegate: RowLayout {
                    required property int index
                    required property var modelData
                    Layout.fillWidth: true
                    InkText { text: modelData.name; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                    InkSwitch {
                        checked: modelData.on
                        enabled: !app.playing && !app.preparer.running
                        onToggled: mods.setCoxxPatch(index, checked)
                    }
                }
            }
        }
    }
    FileDialog {
        id: coxxDialog
        title: qsTr("Choose Coxxs’ Splatoon 3 11.3.0 patch file")
        nameFilters: [qsTr("IPSwitch patches (*.pchtxt)")]
        onAccepted: if (!app.playing && !app.preparer.running) mods.importCoxxPatches(selectedFile)
    }

    FolderDialog {
        id: folderDialog
        title: qsTr("Choose a mod's folder")
        onAccepted: mods.add(selectedFolder.toString())
    }
    FileDialog {
        id: archiveDialog
        title: qsTr("Choose a mod's archive")
        nameFilters: [qsTr("Archives (*.zip *.7z *.rar)"), qsTr("All files (*)")]
        onAccepted: mods.add(selectedFile.toString())
    }
    Dialog {
        id: removeDialog
        property string name: ""
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Remove %1?").arg(name)
        standardButtons: Dialog.Ok | Dialog.Cancel
        Text { text: qsTr("Its files are deleted from the mods folder.") }
        onAccepted: mods.remove(name)
    }
}
