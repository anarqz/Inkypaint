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
    color: Theme.backdrop
    font.family: Theme.family

    readonly property var panes: [
        { id: "play", title: qsTr("Play"), ink: Theme.panePlay },
        { id: "online", title: qsTr("Online"), ink: Theme.paneOnline },
        { id: "mods", title: qsTr("Mods"), ink: Theme.paneMods },
        { id: "controls", title: qsTr("Controls"), ink: Theme.paneControls },
        { id: "settings", title: qsTr("Settings"), ink: Theme.paneSettings },
        { id: "files", title: qsTr("Files"), ink: Theme.paneFiles }
    ]
    readonly property int paneIndex: Math.max(0, panes.findIndex(pane => pane.id === app.pane))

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
                text: qsTr("Recompile %1?").arg(app.gameName)
                kind: "title"
                wrapMode: Text.WordWrap
                Layout.fillWidth: true; Layout.margins: 24; Layout.bottomMargin: 0
            }
            InkText {
                text: qsTr("This rebuilds the native x86-64 AOT + Vulkan executable from your extracted game files (applying any installed LinkSol patches and enabled ExeFS code mods). Your saves and settings stay intact.")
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
        id: scarletMigrationPopup
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(540, window.width - 48)
        padding: 22
        closePolicy: Popup.CloseOnEscape
        visible: app.scarletMigrationPrompt
        onOpened: transferScarletBtn.forceActiveFocus()
        background: HudPlate { fill: Theme.panel; cut: 16 }
        contentItem: ColumnLayout {
            spacing: 12
            InkText {
                text: qsTr("Transfer data from old ScarletNX Inkypaint?")
                kind: "ink"
                inkSize: 21
                Layout.fillWidth: true
            }
            InkText {
                text: qsTr("Found existing ScarletNX Inkypaint data (%1). Inkypaint v0.4.0 can copy your saves, settings, mods, and cache into a fresh separate folder so it never launches the old ScarletNX binary.").arg(app.scarletMigrationSummary)
                kind: "secondary"
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }
            InkText {
                text: qsTr("From: %1").arg(app.scarletMigrationSource)
                kind: "caption"
                font.family: Theme.mono
                elide: Text.ElideMiddle
                Layout.fillWidth: true
            }
            InkText {
                text: qsTr("To:   %1").arg(app.scarletMigrationTarget)
                kind: "caption"
                font.family: Theme.mono
                elide: Text.ElideMiddle
                Layout.fillWidth: true
            }
            InkText {
                visible: app.scarletMigrationError.length > 0
                text: app.scarletMigrationError
                color: Theme.warning
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 10
                Item { Layout.fillWidth: true }
                InkButton {
                    text: qsTr("No Thanks")
                    onClicked: app.dismissScarletMigration()
                }
                InkButton {
                    id: transferScarletBtn
                    text: qsTr("Transfer Data")
                    prominent: true
                    tint: Theme.lime
                    onClicked: app.acceptScarletMigration()
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                }
            }
        }
    }

    Popup {
        id: artworkCredits
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        width: 360
        padding: 20
        background: Rectangle { radius: 18; color: Theme.dusk; border.color: Theme.glassBorder }
        contentItem: ColumnLayout {
            spacing: 10
            InkText { text: qsTr("Artwork credits"); kind: "title" }
            InkText { text: qsTr("Pixel icons © 2023 hacceuee"); Layout.fillWidth: true }
            RowLayout {
                InkButton {
                    text: qsTr("Icon collection")
                    onClicked: Qt.openUrlExternally("https://github.com/hacceuee/s3-pixel-icons")
                }
                InkButton {
                    text: "CC BY-NC 4.0"
                    onClicked: Qt.openUrlExternally("https://creativecommons.org/licenses/by-nc/4.0/")
                }
            }
            InkButton {
                text: qsTr("Logo by RapBattleEditor0510")
                onClicked: Qt.openUrlExternally("https://www.deviantart.com/rapbattleeditor0510/art/%5BLogo%5D-Splatoon-3-Logo-Recreation-Transparent-871244558")
            }
            InkText {
                visible: Theme.hasDisplayFont && !Theme.glass
                text: "Project Paintball © 2015 JapanYoshi/UkiyoMoji"
                kind: "caption"
                Layout.fillWidth: true
            }
            InkButton { text: qsTr("Close"); onClicked: artworkCredits.close() }
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillHeight: true
            Layout.preferredWidth: window.width < 820 ? 172 : 208
            color: Theme.sidebar
            Rectangle {
                anchors.right: parent.right
                width: 1
                height: parent.height
                visible: !Theme.glossy
                color: Theme.rim
            }
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 12
                anchors.topMargin: 18
                spacing: 4
                HudPlate {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 12
                    Layout.preferredHeight: 60
                    fill: Theme.panelRaised
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 10
                        SplatMark { visible: window.width >= 820 && Theme.ink; splat: "burst"; color: Theme.lime; size: 30 }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 0
                            InkText { text: app.gameName; kind: "ink"; inkSize: 17; Layout.fillWidth: true; elide: Text.ElideRight; wrapMode: Text.NoWrap }
                            InkText { text: app.prepared ? app.gameVersion + " · nxnative" : qsTr("Not set up"); kind: "caption"; Layout.fillWidth: true; elide: Text.ElideRight }
                        }
                    }
                }
                Repeater {
                    model: window.panes
                    delegate: AbstractButton {
                        id: nav
                        required property var modelData
                        readonly property bool selected: app.pane === modelData.id
                        text: modelData.title
                        hoverEnabled: true
                        focusPolicy: Qt.StrongFocus
                        Accessible.selected: selected
                        onClicked: app.pane = modelData.id
                        Keys.onReturnPressed: clicked()
                        Keys.onEnterPressed: clicked()
                        Layout.fillWidth: true
                        Layout.preferredHeight: 46
                        leftPadding: 16
                        rightPadding: 10
                        HoverHandler { cursorShape: Qt.PointingHandCursor }
                        background: Item {
                            HudPlate {
                                anchors.fill: parent
                                visible: !Theme.glossy
                                cut: 10
                                edge: nav.activeFocus ? Theme.lime : nav.selected ? Theme.navSelectedEdge : nav.hovered ? Theme.rim : "transparent"
                                fill: nav.selected ? Theme.navSelected : nav.hovered ? (Theme.glass ? Theme.surfaceHover : Theme.panelRaised) : "transparent"
                                Rectangle {
                                    anchors.left: parent.left
                                    anchors.leftMargin: 5
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 3
                                    height: 18
                                    radius: 1
                                    color: Theme.glass ? Theme.text : Theme.magenta
                                    opacity: nav.selected ? 1 : 0
                                    Behavior on opacity { NumberAnimation { duration: 140 } }
                                }
                            }
                            Rectangle {
                                anchors.fill: parent
                                visible: Theme.glossy
                                radius: height / 2
                                color: nav.selected ? Theme.glossyPillFillSelected : Theme.glossyPillFill
                                antialiasing: true
                            }
                            GlossyButtonBg {
                                anchors.fill: parent
                                visible: Theme.glossy
                                radius: height / 2
                                color: nav.selected || nav.hovered ? Theme.glossyPillBubbleLit : Theme.glossyPillBubble
                                animate: false
                            }
                            Canvas {
                                anchors.fill: parent
                                visible: Theme.glossy
                                onWidthChanged: requestPaint()
                                onHeightChanged: requestPaint()
                                onPaint: {
                                    const ctx = getContext("2d")
                                    const w = width
                                    const h = height
                                    ctx.clearRect(0, 0, w, h)
                                    if (w <= 1 || h <= 1)
                                        return
                                    const r = h / 2
                                    ctx.save()
                                    ctx.beginPath()
                                    ctx.moveTo(r, 0)
                                    ctx.lineTo(w - r, 0)
                                    ctx.arc(w - r, r, r, -Math.PI / 2, 0)
                                    ctx.lineTo(w, h - r)
                                    ctx.arc(w - r, h - r, r, 0, Math.PI / 2)
                                    ctx.lineTo(r, h)
                                    ctx.arc(r, h - r, r, Math.PI / 2, Math.PI)
                                    ctx.lineTo(0, r)
                                    ctx.arc(r, r, r, Math.PI, 1.5 * Math.PI)
                                    ctx.closePath()
                                    ctx.clip()
                                    let g = ctx.createLinearGradient(0, 0, 0, h)
                                    g.addColorStop(0, "rgba(255,255,255,0.26)")
                                    g.addColorStop(0.42, "rgba(255,255,255,0)")
                                    g.addColorStop(0.58, "rgba(255,255,255,0)")
                                    g.addColorStop(1, "rgba(255,255,255,0.08)")
                                    ctx.fillStyle = g
                                    ctx.fillRect(0, 0, w, h)
                                    g = ctx.createLinearGradient(0, 0, w, 0)
                                    g.addColorStop(0, "rgba(255,255,255,0.09)")
                                    g.addColorStop(0.24, "rgba(255,255,255,0)")
                                    g.addColorStop(0.76, "rgba(255,255,255,0)")
                                    g.addColorStop(1, "rgba(255,255,255,0.09)")
                                    ctx.fillStyle = g
                                    ctx.fillRect(0, 0, w, h)
                                    g = ctx.createLinearGradient(0, 0, 0, h * 0.22)
                                    g.addColorStop(0, "rgba(255,255,255,0.07)")
                                    g.addColorStop(1, "rgba(255,255,255,0)")
                                    ctx.fillStyle = g
                                    ctx.fillRect(0, 0, w, h)
                                    ctx.restore()
                                }
                            }
                            Rectangle {
                                anchors.fill: parent
                                visible: Theme.glossy
                                radius: height / 2
                                color: "transparent"
                                border.width: 3
                                border.color: nav.selected || nav.hovered || nav.activeFocus ? "#ffffff" : Qt.rgba(1, 1, 1, 0.82)
                                antialiasing: true
                            }
                        }
                        contentItem: RowLayout {
                            spacing: 10
                            PixelIcon { name: nav.modelData.id; size: 24 }
                            InkText {
                                text: nav.text
                                kind: "ink"
                                inkSize: 16
                                color: Theme.glossy ? modelData.ink : (nav.selected || nav.hovered ? Theme.text : Theme.textMuted)
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                wrapMode: Text.NoWrap
                            }
                            Rectangle {
                                readonly property string label: modelData.id === "files" && app.preparer.running
                                        ? (app.preparer.fraction > 0 && app.preparer.fraction < 1 ? Math.floor(app.preparer.fraction * 100) + "%" : "…")
                                        : modelData.id === "online" && app.online.incoming.length > 0 ? String(app.online.incoming.length)
                                        : modelData.id === "mods" && app.mods.needsRecompile ? "!" : ""
                                visible: label !== ""
                                radius: 9
                                color: Qt.rgba(1, 1, 1, 0.14)
                                implicitWidth: badge.implicitWidth + 14
                                implicitHeight: 20
                                Text { id: badge; anchors.centerIn: parent; text: parent.label; color: Theme.text; font.pixelSize: 12; font.weight: Font.Bold }
                            }
                        }
                    }
                }
                Item { Layout.fillHeight: true }
                Row {
                    spacing: 8
                    Layout.margins: 6
                    SplatMark { visible: Theme.ink; splat: "drip"; color: Theme.purple; size: 30; angle: -18 }
                    InkText { text: "inkypaint"; kind: "ink"; inkSize: 20; anchors.verticalCenter: parent.verticalCenter }
                }
                InkText {
                    text: "v" + app.version
                    kind: "caption"
                    Layout.leftMargin: 8
                }
                Button {
                    id: creditsButton
                    text: qsTr("Artwork credits")
                    Layout.leftMargin: 8
                    hoverEnabled: true
                    padding: 0
                    topPadding: 3
                    bottomPadding: 3
                    onClicked: artworkCredits.open()
                    background: null
                    contentItem: InkText {
                        text: creditsButton.text
                        kind: "caption"
                        font.underline: creditsButton.hovered || creditsButton.activeFocus
                        color: creditsButton.activeFocus ? Theme.lime : Theme.secondary
                    }
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            InkBackdrop {
                anchors.fill: parent
                strength: window.paneIndex === 0 ? 1 : 0.68
            }
            StackLayout {
                anchors.fill: parent
                currentIndex: window.paneIndex
                PlayPage {}
                OnlinePage {}
                ModsPage {}
                ControlsPage {}
                SettingsPage {}
                FilesPage {}
            }
        }
    }
}
