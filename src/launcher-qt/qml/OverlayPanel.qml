// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// The in-game overlay, drawn by the game over its own frame (OverlayHost
// renders it offscreen). Friends, the website's matchmaking view with its
// controls, and a few quick settings; or, while closed, a toast. Everything
// is reachable with arrows / a controller: Up/Down walk the focus chain, A
// presses, B goes back or closes, L/R switch tabs.
FocusScope {
    id: panel
    width: 1777
    height: 1000
    focus: true

    property int tab: 0
    // Friends and Matchmaking are LinkSol's: not there when a mod takes the game online
    readonly property bool onlyQuick: app.pluginOnline !== "" && !overlay.sample
    readonly property var tabs: onlyQuick ? [qsTr("Quick")] : [qsTr("Friends"), qsTr("Matchmaking"), qsTr("Quick")]
    property string confirmKey: ""
    property bool showOffline: false
    property bool showAllModes: false
    property var now: new Date()
    readonly property var mm: overlay.mm
    readonly property var mine: mm.mine || []

    // Directions, A and B reach the panel as the launcher's own controller
    // navigation (FocusNav: Tab / Backtab through the focus chain, Space,
    // Escape). OverlayHost calls this for the rest of the game's NavCodes
    // (overlay_shm.h): L/R switch tabs, X refreshes matchmaking.
    function navigate(code) {
        switch (code) {
        case 7: switchTab(-1); break                         // PrevTab
        case 8: switchTab(1); break                          // NextTab
        case 9: if (tab === 1) overlay.refreshMatchmaking(); break // Action
        }
    }
    // Keeps the focused control in view and logs it in the self-test.
    Connections {
        target: panel.Window.window
        function onActiveFocusItemChanged() {
            const item = panel.Window.activeFocusItem
            if (!item) return
            panel.reveal(item)
            if (overlay.sample) console.info("[overlay] focus:", item, item.text !== undefined ? item.text : "")
        }
    }
    // Scrolls the focused item's page so it is in view.
    function reveal(item) {
        let flick = item.parent
        while (flick && !(flick instanceof Flickable)) flick = flick.parent
        if (!flick) return
        const p = item.mapToItem(flick.contentItem, 0, 0)
        const margin = 24
        const set = (y) => { if (flick.keep) flick.keep(y); else flick.contentY = y }
        if (p.y - margin < flick.contentY) set(Math.max(0, p.y - margin))
        else if (p.y + item.height + margin > flick.contentY + flick.height)
            set(Math.min(Math.max(0, flick.contentHeight - flick.height), p.y + item.height + margin - flick.height))
    }
    function back() {
        if (confirmKey !== "") { confirmKey = ""; return }
        overlay.requestClose()
    }
    function switchTab(delta) {
        tab = (tab + delta + tabs.length) % tabs.length
        tabRepeater.itemAt(tab).forceActiveFocus()
    }
    // A press that needs a second press to confirm (the website's confirm()).
    function confirmOr(key, run) {
        if (confirmKey === key) { confirmKey = ""; run() }
        else { confirmKey = key; confirmTimer.restart() }
    }
    Timer { id: confirmTimer; interval: 4000; onTriggered: panel.confirmKey = "" }
    Timer {
        interval: 250; repeat: true; running: overlay.open
        onTriggered: panel.now = new Date()
    }
    Keys.onEscapePressed: back()
    Keys.onPressed: (event) => {
        if (event.key === Qt.Key_Tab && (event.modifiers & Qt.ControlModifier)) {
            switchTab(event.modifiers & Qt.ShiftModifier ? -1 : 1); event.accepted = true
        }
    }
    Connections {
        target: overlay
        function onOpenChanged() {
            if (overlay.open) { panel.confirmKey = ""; tabRepeater.itemAt(panel.tab).forceActiveFocus() }
        }
    }
    Component.onCompleted: tabRepeater.itemAt(0).forceActiveFocus()

    // ---- helpers shared with the website's matchmaking page (assets/mm/mm.js)
    function modeName(mode) {
        const key = String(mode || "").split("/").pop()
        const names = {
            regular_match_config: qsTr("Regular Battle (Turf War)"),
            bankara_match_open_oneshot_config: qsTr("Anarchy Battle (Open)"),
            bankara_match_challenge_oneshot_config: qsTr("Anarchy Battle (Series)"),
            coop_regular_config: qsTr("Salmon Run"), coop_bigrun_config: qsTr("Big Run"),
            coop_plus: qsTr("Freelance+"), coop_private_config: qsTr("Salmon Run — Private Job"),
            coop_team_contest_config: qsTr("Eggstra Work"),
            fest_match_challenge_oneshot_config: qsTr("Splatfest Battle (Pro)"),
            fest_match_challenge_config: qsTr("Splatfest Battle (Pro)"),
            fest_match_regular_normal_config: qsTr("Splatfest Battle (Open)"),
            fest_match_regular_direct_pair_config: qsTr("Splatfest Battle (Open) — Meeting the other team"),
            fest_match_tricolor_oneshot_config: qsTr("Tricolor Battle"),
            fest_match_tricolor_team_config: qsTr("Tricolor Battle — Team"),
            private_match_config: qsTr("Private Battle"), minigame_config: qsTr("Tableturf Battle"),
            league_match_normal_oneshot_config: qsTr("Challenge"),
            league_match_ignore_weapon_type_oneshot_config: qsTr("Challenge — Any Weapon Composition"),
            league_match_pair_oneshot_config: qsTr("Challenge — Pair"),
            league_match_tournament_oneshot_config: qsTr("Challenge — Tournament"),
            league_match_x_playoff_oneshot_config: qsTr("Challenge — X Playoff"),
            x_match_lower_oneshot_config: qsTr("X Battle — Lower Power Bracket"),
            x_match_upper_oneshot_config: qsTr("X Battle — Upper Power Bracket"),
            regular: qsTr("Regular Battle (Turf War)"), turf: qsTr("Regular Battle (Turf War)"),
            bankara: qsTr("Anarchy Battle"), coop: qsTr("Salmon Run"),
            private: qsTr("Private Battle"), join_room: qsTr("Join Friend’s Room")
        }
        if (names[key]) return names[key]
        const series = /^bankara_match_challenge_(ar|cl|gl|lf)(_team)?_config$/.exec(key)
        if (series) {
            const rules = { ar: qsTr("Splat Zones"), cl: qsTr("Clam Blitz"), gl: qsTr("Rainmaker"), lf: qsTr("Tower Control") }
            return qsTr("Anarchy Battle (Series) — %1").arg(rules[series[1]]) + (series[2] ? qsTr(" — Same Team") : "")
        }
        const room = /^join_room_(2|4|8)_no_referee_config$/.exec(key)
        if (room) return qsTr("Join Friend’s Room — %1 Players").arg(room[1])
        return key.replace(/_config$/, "").replace(/_/g, " ") || qsTr("Unknown mode")
    }
    function isBot(id) { return typeof id === "string" && id.length === 16 && id.startsWith("b0") }
    function isMine(id) { return mine.indexOf(id) >= 0 }
    function nameOf(id) {
        const n = (mm.names || {})[id]
        return n ? (n.nickname || n.username) : isBot(id) ? qsTr("Bot %1").arg(id.slice(-4)) : qsTr("Someone")
    }
    function elapsed() { return overlay.mmFetched ? Math.max(0, Math.floor((now - overlay.mmFetched) / 1000)) : 0 }
    function waited(sec) { return sec < 60 ? qsTr("%1s").arg(sec) : qsTr("%1m %2s").arg(Math.floor(sec / 60)).arg(sec % 60) }
    function phaseName(p) {
        const phases = { connected: qsTr("In the lobby"), starting: qsTr("Match starting"), ready: qsTr("Everyone loaded in"),
                         results: qsTr("Results in"), rematch_waiting: qsTr("Waiting for a rematch"), rematch_locked: qsTr("Rematch lobby locked") }
        return phases[p] || qsTr("Forming")
    }
    function countdownText(m) {
        if (!m.countdown) return ""
        if (m.paused) return qsTr("Paused%1 · %2s left").arg(m.pausedBy ? qsTr(" by %1").arg(nameOf(m.pausedBy)) : "").arg(m.countdownSeconds)
        if (m.held) return qsTr("Uneven teams, waiting · closes in %1s").arg(Math.max(0, m.limitSeconds - elapsed()))
        return qsTr("Starts in %1s").arg(Math.max(0, m.countdownSeconds - elapsed()))
    }
    function hhmmss(secs) {
        const h = Math.floor(secs / 3600), m = Math.floor(secs / 60) % 60, s = secs % 60
        return (h > 0 ? h + ":" + String(m).padStart(2, "0") : String(m)) + ":" + String(s).padStart(2, "0")
    }
    function act(key, path, body) { overlay.mmAction(key, path, body === undefined ? ({}) : body) }
    function enc(s) { return encodeURIComponent(s) }
    readonly property var myRoom: {
        const ss = mm.sessions || []
        for (let i = 0; i < ss.length; i++)
            if ((ss[i].players || []).some(isMine) || (ss[i].rematch && ss[i].rematch.users.some(isMine))) return ss[i]
        return null
    }

    // ---- the open overlay
    Rectangle {
        id: dim
        anchors.fill: parent
        visible: overlay.open
        color: Qt.rgba(0.067, 0.059, 0.094, 0.74)
        SplatMark { x: -90; y: parent.height - 260; splat: "burst"; color: Theme.primaryInk; size: 360; angle: 18; opacity: 0.16 }
        SplatMark { x: parent.width - 300; y: -70; splat: "drip"; color: Theme.secondaryInk; size: 340; angle: -12; opacity: 0.14 }
        MouseArea { anchors.fill: parent; onWheel: (wheel) => wheel.accepted = true } // nothing under it reaches the game
    }

    ColumnLayout {
        id: shell
        visible: overlay.open
        anchors.fill: parent
        anchors.margins: 36
        spacing: 18

        // Top bar: mark, game, clock, session time, close.
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 74
            HudPlate { anchors.fill: parent; cut: 14; fill: Qt.rgba(0.125, 0.11, 0.153, 0.94); edge: Theme.rim }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 20
                anchors.rightMargin: 14
                spacing: 16
                SplatMark { splat: "burst"; color: Theme.lime; size: 42; angle: -8 }
                InkText { text: "inkypaint"; kind: "ink"; inkSize: 28; wrapMode: Text.NoWrap }
                Rectangle { width: 2; height: 34; color: Theme.rim }
                ColumnLayout {
                    spacing: 0
                    InkText { text: app.gameName; kind: "headline"; wrapMode: Text.NoWrap }
                    InkText {
                        kind: "caption"; wrapMode: Text.NoWrap
                        text: overlay.sessionStart ? qsTr("Playing for %1").arg(panel.hhmmss(Math.max(0, Math.floor((panel.now - overlay.sessionStart) / 1000)))) : ""
                    }
                }
                Item { Layout.fillWidth: true }
                InkText { text: qsTr("Shift+Tab / Home or B to close"); kind: "caption"; wrapMode: Text.NoWrap }
                InkText {
                    text: Qt.formatTime(panel.now, Qt.locale().timeFormat(Locale.ShortFormat))
                    kind: "ink"; inkSize: 26; wrapMode: Text.NoWrap
                }
                InkButton { text: qsTr("Close"); iconText: "✕"; onClicked: overlay.requestClose() }
            }
        }

        // Tabs.
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            InkText { text: "L"; kind: "caption"; font.weight: Font.Bold; color: Theme.tertiary }
            Row {
                id: tabRow
                spacing: 8
                Repeater {
                    id: tabRepeater
                    model: panel.tabs
                    delegate: AbstractButton {
                        id: tabButton
                        required property int index
                        required property string modelData
                        focusPolicy: Qt.StrongFocus
                        hoverEnabled: true
                        implicitWidth: tabLabel.implicitWidth + 44
                        implicitHeight: 48
                        readonly property bool selected: panel.tab === index
                        onClicked: panel.tab = index
                        background: HudPlate {
                            cut: 10
                            fill: tabButton.selected ? Theme.highlight : tabButton.hovered ? "#3a3045" : Qt.rgba(0.125, 0.11, 0.153, 0.94)
                            edge: tabButton.activeFocus ? Theme.lime : tabButton.selected ? Qt.lighter(Theme.highlight, 1.25) : Theme.rim
                        }
                        contentItem: InkText {
                            id: tabLabel
                            text: tabButton.modelData
                            kind: "ink"; inkSize: 20
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            wrapMode: Text.NoWrap
                            color: tabButton.selected && Theme.luminance(Theme.highlight) > 0.18 ? "#000" : Theme.text
                        }
                    }
                }
            }
            InkText { text: "R"; kind: "caption"; font.weight: Font.Bold; color: Theme.tertiary }
            Item { Layout.fillWidth: true }
            InkText {
                visible: overlay.sample
                text: qsTr("TEST DATA")
                kind: "caption"; color: Theme.orange; font.weight: Font.Bold
            }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: panel.onlyQuick ? 2 : panel.tab

            // ---------------- Friends
            OverlayScroll {
                id: friendsPage
                ColumnLayout {
                    width: friendsPage.width
                    spacing: 16

                    HudCard {
                        Layout.fillWidth: true
                        visible: !overlay.signedIn
                        heading: qsTr("LinkSol")
                        InkText { width: parent.width; text: qsTr("Sign in to LinkSol in the launcher's Online tab to see your friends."); color: Theme.secondary }
                    }

                    RowLayout {
                        visible: overlay.signedIn
                        Layout.fillWidth: true
                        spacing: 16
                        // Online friends.
                        HudCard {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 800
                            Layout.alignment: Qt.AlignTop
                            heading: qsTr("Online · %1").arg(friendsCol.onlineCount)
                            tint: Theme.lime
                            ColumnLayout {
                                id: friendsCol
                                width: parent.width
                                spacing: 6
                                readonly property var online: overlay.friends.filter(f => f.online)
                                readonly property var offline: overlay.friends.filter(f => !f.online)
                                readonly property int onlineCount: online.length
                                InkText { visible: friendsCol.onlineCount === 0; text: qsTr("None of your friends are online."); color: Theme.secondary }
                                Repeater {
                                    model: friendsCol.online
                                    delegate: FriendRow { required property var modelData; player: modelData }
                                }
                                OverlayButton {
                                    visible: friendsCol.offline.length > 0
                                    Layout.topMargin: 6
                                    text: (panel.showOffline ? "▾ " : "▸ ") + qsTr("Offline · %1").arg(friendsCol.offline.length)
                                    onClicked: panel.showOffline = !panel.showOffline
                                }
                                Repeater {
                                    model: panel.showOffline ? friendsCol.offline : []
                                    delegate: FriendRow { required property var modelData; player: modelData }
                                }
                                InkText { visible: overlay.friendsError !== ""; text: overlay.friendsError; color: "#ff8a8a"; Layout.fillWidth: true }
                            }
                        }
                        // Requests, add a friend, and you.
                        ColumnLayout {
                            Layout.fillWidth: false
                            Layout.preferredWidth: 560
                            Layout.alignment: Qt.AlignTop
                            spacing: 16
                            HudCard {
                                Layout.fillWidth: true
                                heading: qsTr("Friend requests")
                                tint: Theme.magenta
                                ColumnLayout {
                                    width: parent.width
                                    spacing: 8
                                    InkText { visible: overlay.incoming.length === 0; text: qsTr("No requests right now."); color: Theme.secondary }
                                    Repeater {
                                        model: overlay.incoming
                                        delegate: PlayerRow {
                                            required property var modelData
                                            player: modelData.other
                                            subtitle: qsTr("Wants to be friends")
                                            OverlayButton {
                                                text: qsTr("Accept"); prominent: true
                                                onClicked: overlay.sample ? overlay.showToast(qsTr("Test data"), text) : app.online.accept(modelData.id, modelData.other.nickname)
                                            }
                                            OverlayButton {
                                                text: qsTr("Decline"); destructive: true
                                                onClicked: overlay.sample ? overlay.showToast(qsTr("Test data"), text) : app.online.decline(modelData.id)
                                            }
                                        }
                                    }
                                }
                            }
                            HudCard {
                                Layout.fillWidth: true
                                heading: qsTr("Add a friend")
                                ColumnLayout {
                                    width: parent.width
                                    spacing: 10
                                    InkText { text: qsTr("Their friend code or LinkSol user name."); kind: "caption"; Layout.fillWidth: true }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8
                                        InkField {
                                            id: addField
                                            Layout.fillWidth: true
                                            placeholderText: qsTr("SW-1234-5678-9012")
                                            onAccepted: addButton.clicked()
                                        }
                                        OverlayButton {
                                            id: addButton
                                            text: qsTr("Send")
                                            prominent: true
                                            enabled: addField.text.trim() !== ""
                                            onClicked: { if (!overlay.sample) app.online.sendRequest(addField.text.trim()); addField.text = "" }
                                        }
                                    }
                                    InkText {
                                        visible: !overlay.sample && app.online.notice !== ""
                                        text: app.online.notice; kind: "caption"; color: Theme.lime; Layout.fillWidth: true
                                    }
                                }
                            }
                            HudCard {
                                Layout.fillWidth: true
                                heading: qsTr("You")
                                PlayerRow {
                                    width: parent.width
                                    player: overlay.me
                                    presence: true
                                    subtitle: overlay.me.friendCode || ""
                                }
                            }
                        }
                    }
                }
            }

            // ---------------- Matchmaking
            OverlayScroll {
                id: mmPage
                ColumnLayout {
                    width: mmPage.width
                    spacing: 14

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        InkText {
                            Layout.fillWidth: true
                            color: Theme.secondary
                            text: overlay.mmLoaded
                                  ? qsTr("%1 queuing · %2 rooms open · a short match waits %3s (Salmon Run %4s)")
                                      .arg(panel.mm.waiting || 0).arg((panel.mm.sessions || []).length)
                                      .arg(panel.mm.versusGraceSeconds || 0).arg(panel.mm.coopGraceSeconds || 0)
                                  : overlay.mmError === "" ? qsTr("Loading matchmaking…") : ""
                        }
                        RowLayout {
                            visible: overlay.mmLoaded && panel.mm.moderator === true
                            spacing: 8
                            InkText { text: qsTr("Show all modes"); kind: "caption" }
                            InkSwitch { checked: panel.showAllModes; onToggled: panel.showAllModes = checked }
                            InkText { text: qsTr("Ban Grizzco weapons"); kind: "caption"; Layout.leftMargin: 10 }
                            InkSwitch {
                                checked: !!panel.mm.grizzcoBanned
                                enabled: overlay.mmBusy === ""
                                onToggled: panel.act("grizzco", "/matchmaking/grizzco", { banned: checked })
                            }
                        }
                        InkText {
                            visible: overlay.mmLoaded && panel.mm.moderator !== true && !!panel.mm.grizzcoBanned
                            text: qsTr("Grizzco weapons are banned right now.")
                            kind: "caption"; color: Theme.orange
                        }
                        OverlayButton { text: qsTr("Refresh"); iconText: "↻"; onClicked: overlay.refreshMatchmaking() }
                    }

                    // Errors inline.
                    Item {
                        visible: overlay.mmError !== ""
                        Layout.fillWidth: true
                        implicitHeight: errText.implicitHeight + 24
                        HudPlate { anchors.fill: parent; cut: 8; fill: Qt.rgba(0.35, 0.08, 0.12, 0.92); edge: "#ff8a8a" }
                        InkText { id: errText; x: 14; y: 12; width: parent.width - 28; text: overlay.mmError; color: "#ffd0d0" }
                    }

                    // Your room first.
                    Loader {
                        Layout.fillWidth: true
                        active: panel.myRoom !== null
                        visible: active
                        sourceComponent: panel.myRoom && panel.myRoom.rematch ? rematchCard : roomCard
                        property var session: panel.myRoom
                        property bool highlight: true
                    }

                    InkText { visible: overlay.mmLoaded; text: qsTr("Queues"); kind: "ink"; inkSize: 22; Layout.topMargin: 4 }
                    Repeater {
                        model: (panel.mm.sessions || []).filter(s => s.rematch && s !== panel.myRoom)
                        delegate: Loader {
                            required property var modelData
                            Layout.fillWidth: true
                            sourceComponent: rematchCard
                            property var session: modelData
                            property bool highlight: false
                        }
                    }
                    Repeater {
                        id: modeRepeater
                        model: (panel.mm.modes || []).filter(m => m.waiting.length > 0 || (panel.mm.moderator && panel.showAllModes))
                        delegate: ModeCard { required property var modelData; mode: modelData }
                    }
                    HudCard {
                        visible: overlay.mmLoaded && modeRepeater.count === 0
                        Layout.fillWidth: true
                        InkText { width: parent.width; text: qsTr("Nobody is queuing right now."); color: Theme.secondary }
                    }

                    InkText { visible: overlay.mmLoaded; text: qsTr("Rooms"); kind: "ink"; inkSize: 22; Layout.topMargin: 4 }
                    InkText {
                        visible: overlay.mmLoaded && (panel.mm.botsWaiting || 0) > 0
                        text: qsTr("%n bot worker(s) waiting", "", panel.mm.botsWaiting || 0); kind: "caption"
                    }
                    Repeater {
                        id: roomRepeater
                        model: (panel.mm.sessions || []).filter(s => !s.rematch && s !== panel.myRoom)
                        delegate: Loader {
                            required property var modelData
                            Layout.fillWidth: true
                            sourceComponent: roomCard
                            property var session: modelData
                            property bool highlight: false
                        }
                    }
                    HudCard {
                        visible: overlay.mmLoaded && (panel.mm.sessions || []).length === 0
                        Layout.fillWidth: true
                        InkText { width: parent.width; text: qsTr("No rooms are open."); color: Theme.secondary }
                    }
                }
            }

            // ---------------- Quick
            OverlayScroll {
                id: quickPage
                ColumnLayout {
                    width: Math.min(quickPage.width, 900)
                    spacing: 16
                    HudCard {
                        Layout.fillWidth: true
                        heading: qsTr("In game")
                        ColumnLayout {
                            width: parent.width
                            spacing: 14
                            QuickRow {
                                title: qsTr("Performance HUD")
                                detail: qsTr("Frame rate and frame times in the corner (F3).")
                                InkSwitch { checked: overlay.perfHud; onToggled: overlay.requestPerfHud(checked) }
                            }
                            QuickRow {
                                title: qsTr("Discord presence")
                                detail: qsTr("Show what you're playing on your Discord profile.")
                                InkSwitch { checked: app.discordPresence; onToggled: app.discordPresence = checked }
                            }
                        }
                    }
                    HudCard {
                        Layout.fillWidth: true
                        heading: qsTr("Launcher")
                        ColumnLayout {
                            width: parent.width
                            spacing: 14
                            QuickRow {
                                title: qsTr("Game log")
                                detail: qsTr("Opens the logs folder on the desktop.")
                                OverlayButton { text: qsTr("Open logs folder"); onClicked: app.revealGameLog() }
                            }
                            QuickRow {
                                title: qsTr("Back to the launcher")
                                detail: qsTr("Shows the launcher window. The game keeps running.")
                                OverlayButton { text: qsTr("Show launcher"); onClicked: { tray.showWindow(); overlay.requestClose() } }
                            }
                            QuickRow {
                                title: qsTr("Close the Game")
                                detail: qsTr("The game will close.")
                                OverlayButton {
                                    text: panel.confirmKey === "closeGame" ? qsTr("Close %1?").arg(app.gameName) : qsTr("Close the Game")
                                    destructive: true
                                    onClicked: panel.confirmOr("closeGame", () => app.stop())
                                }
                            }
                        }
                    }
                }
            }
        }

        InkText {
            Layout.alignment: Qt.AlignHCenter
            kind: "caption"; color: Theme.tertiary
            text: qsTr("D-pad move · A select · B back · L/R switch tabs · X refresh")
        }
    }

    // ---- toast while the overlay is closed
    Item {
        id: toast
        readonly property var info: overlay.toast
        visible: !overlay.open && info.title !== undefined
        width: 440
        height: toastRow.implicitHeight + 32
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 28
        HudPlate { anchors.fill: parent; cut: 12; fill: Qt.rgba(0.125, 0.11, 0.153, 0.96); edge: Theme.lime }
        Rectangle { x: 0; y: 14; width: 4; height: parent.height - 28; color: Theme.lime }
        RowLayout {
            id: toastRow
            x: 20; y: 16
            width: parent.width - 40
            spacing: 14
            Item {
                width: 46; height: 46
                Avatar { visible: !!toast.info.pid; name: toast.info.title || ""; pid: toast.info.pid || ""; size: 46 }
                SplatMark { visible: !toast.info.pid; splat: "burst"; color: Theme.lime; size: 46 }
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                InkText { text: toast.info.title || ""; font.weight: Font.Bold; wrapMode: Text.NoWrap; elide: Text.ElideRight; Layout.fillWidth: true }
                InkText { text: toast.info.body || ""; color: Theme.secondary; Layout.fillWidth: true }
            }
            InkText { text: qsTr("Shift+Tab"); kind: "caption"; color: Theme.tertiary; Layout.alignment: Qt.AlignTop }
        }
    }

    // ---- components
    component OverlayScroll: Flickable {
        id: scroll
        clip: true
        contentWidth: width
        contentHeight: contentItem.childrenRect.height + 12
        boundsBehavior: Flickable.StopAtBounds
        // Dragging the bar moves contentY without a flick, so its release keeps the spot too.
        ScrollBar.vertical: ScrollBar {
            policy: ScrollBar.AsNeeded
            onPressedChanged: if (!pressed) scroll.keptY = scroll.contentY
        }
        // Where the player left the page. A refresh (every 3 s while matchmaking is open) rebuilds
        // the page's cards, which shrinks the content for a moment and pulls the view back up;
        // the view returns here once the cards are laid out again.
        property real keptY: 0
        function keep(y) {
            keptY = y
            contentY = y
        }
        onMovementEnded: keptY = contentY
        onContentHeightChanged: {
            if (moving) return
            const y = Math.min(keptY, Math.max(0, contentHeight - height))
            if (contentY !== y) contentY = y
        }
    }

    component OverlayButton: InkButton {}

    component QuickRow: RowLayout {
        property string title
        property string detail
        default property alias trailing: end.data
        Layout.fillWidth: true
        spacing: 16
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            InkText { text: title; kind: "headline" }
            InkText { text: detail; kind: "caption"; Layout.fillWidth: true }
        }
        Row { id: end; spacing: 8 }
    }

    component FriendRow: Item {
        id: fr
        property var player: ({})
        Layout.fillWidth: true
        implicitHeight: 54
        HudPlate { anchors.fill: parent; cut: 8; fill: Qt.rgba(1, 1, 1, 0.03); edge: "transparent"; visible: fr.player.playingThisGame === true }
        PlayerRow {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            player: fr.player
            presence: true
            subtitle: fr.player.playingThisGame ? qsTr("Playing Splatoon 3")
                    : fr.player.playing ? qsTr("Playing another game")
                    : fr.player.online ? qsTr("Online") : qsTr("Offline")
        }
    }

    // A queue (mmMode), with the site's controls for who may use them.
    component ModeCard: HudCard {
        id: mc
        property var mode: ({})
        readonly property bool imIn: (mode.waiting || []).some(t => panel.isMine(t.userId) || (t.members || []).some(panel.isMine))
        readonly property bool mod: panel.mm.moderator === true
        readonly property int count: (mode.waiting || []).length
        Layout.fillWidth: true
        tint: imIn ? Theme.lime : "transparent"
        ColumnLayout {
            width: parent.width
            spacing: 10
            RowLayout {
                Layout.fillWidth: true
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    InkText { text: panel.modeName(mc.mode.mode); kind: "ink"; inkSize: 21 }
                    InkText {
                        kind: "caption"
                        text: qsTr("%1 of %2").arg(mc.count).arg(mc.mode.size) + " · "
                              + (mc.count === 0 ? qsTr("nobody waiting") : mc.count < mc.mode.size ? qsTr("%1 short of a full match").arg(mc.mode.size - mc.count) : qsTr("enough to start"))
                              + (mc.mode.overridden ? qsTr(" · custom size") : "")
                    }
                }
                InkText {
                    text: panel.countdownText(mc.mode)
                    color: mc.mode.paused ? Theme.orange : Theme.lime
                    font.weight: Font.Bold
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: mc.mode.waiting || []
                    delegate: Ticket {
                        required property var modelData
                        pid: modelData.userId
                        extra: (modelData.members || []).length ? "+ " + modelData.members.map(panel.nameOf).join(", ") : ""
                        note: panel.waited(modelData.waitingForSeconds + panel.elapsed())
                        OverlayButton {
                            visible: mc.mod && !!modelData.id
                            text: panel.confirmKey === "drop" + modelData.id ? qsTr("Drop?") : qsTr("Drop")
                            destructive: true
                            onClicked: panel.confirmOr("drop" + modelData.id, () => panel.act("drop", "/matchmaking/tickets/" + panel.enc(modelData.id) + "/cancel"))
                        }
                    }
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: mc.count > 0 && (mc.mod || mc.imIn) || mc.mod
                OverlayButton {
                    visible: mc.count > 0 && (mc.mod || mc.imIn)
                    prominent: true
                    enabled: overlay.mmBusy === ""
                    readonly property string key: "start" + mc.mode.mode
                    text: panel.confirmKey === key ? qsTr("Start with %1 of %2? Press again").arg(mc.count).arg(mc.mode.size) : qsTr("Start now")
                    onClicked: {
                        const go = () => panel.act("start", "/matchmaking/modes/" + panel.enc(mc.mode.mode) + "/start")
                        if (mc.count < mc.mode.size) panel.confirmOr(key, go); else go()
                    }
                }
                OverlayButton {
                    visible: (mc.mod || mc.imIn) && mc.mode.countdown === true
                    enabled: overlay.mmBusy === ""
                    text: mc.mode.paused ? qsTr("▶ Resume countdown") : qsTr("⏸ Pause countdown")
                    onClicked: panel.act("pause", "/matchmaking/modes/" + panel.enc(mc.mode.mode) + (mc.mode.paused ? "/resume" : "/pause"))
                }
                Row {
                    visible: mc.mod
                    spacing: 6
                    InkText { text: qsTr("Players"); kind: "caption"; anchors.verticalCenter: parent.verticalCenter }
                    OverlayButton {
                        text: "−"; enabled: overlay.mmBusy === "" && mc.mode.size > 1
                        onClicked: panel.act("size", "/matchmaking/modes/" + panel.enc(mc.mode.mode) + "/size", { players: mc.mode.size - 1 })
                    }
                    InkText { text: mc.mode.size; kind: "headline"; anchors.verticalCenter: parent.verticalCenter; width: 28; horizontalAlignment: Text.AlignHCenter }
                    OverlayButton {
                        text: "+"; enabled: overlay.mmBusy === "" && mc.mode.size < 16
                        onClicked: panel.act("size", "/matchmaking/modes/" + panel.enc(mc.mode.mode) + "/size", { players: mc.mode.size + 1 })
                    }
                }
            }
        }
    }

    // A player chip: avatar, name, "you", a note, and optional trailing buttons.
    component Ticket: Item {
        id: tk
        property string pid
        property string extra
        property string note
        property string tag
        property bool dim: false
        default property alias trailing: tail.data
        implicitWidth: tkRow.implicitWidth + 24
        implicitHeight: 52
        opacity: dim ? 0.45 : 1
        HudPlate {
            anchors.fill: parent; cut: 8
            fill: panel.isMine(tk.pid) ? Qt.tint(Theme.panelRaised, Qt.rgba(0.8, 0.95, 0.2, 0.12)) : Theme.panelRaised
            edge: panel.isMine(tk.pid) ? Theme.lime : Theme.rim
        }
        RowLayout {
            id: tkRow
            x: 10
            anchors.verticalCenter: parent.verticalCenter
            spacing: 10
            Avatar { name: panel.nameOf(tk.pid); pid: tk.pid; size: 34 }
            ColumnLayout {
                spacing: 0
                RowLayout {
                    spacing: 6
                    InkText { text: panel.nameOf(tk.pid); font.weight: Font.DemiBold; wrapMode: Text.NoWrap }
                    InkText { visible: panel.isMine(tk.pid); text: qsTr("you"); kind: "caption"; color: Theme.lime }
                    InkText { visible: tk.tag !== ""; text: tk.tag; kind: "caption"; color: Theme.orange }
                }
                InkText { visible: tk.extra !== "" || tk.note !== ""; text: [tk.extra, tk.note].filter(s => s).join(" · "); kind: "caption"; wrapMode: Text.NoWrap }
            }
            Row { id: tail; spacing: 6 }
        }
    }

    // An open room (mmSession). Adding bots is moderator-only on LinkSol; the room's host or a
    // moderator can kick the bots already in it.
    Component {
        id: roomCard
        HudCard {
            id: rc
            readonly property var s: parent ? parent.session : ({})
            readonly property bool mod: panel.mm.moderator === true
            readonly property bool canKick: !!s.room && (mod || panel.isMine(s.host))
            readonly property bool canAdd: !!s.room && mod
            readonly property var players: s.players || []
            readonly property var loading: s.loading || []
            property int botCount: 1
            tint: parent && parent.highlight ? Theme.lime : "transparent"
            heading: parent && parent.highlight ? qsTr("Your room") : ""
            ColumnLayout {
                width: parent.width
                spacing: 10
                ColumnLayout {
                    spacing: 2
                    InkText { text: panel.modeName(rc.s.mode); kind: "ink"; inkSize: 21 }
                    InkText {
                        kind: "caption"
                        text: qsTr("%n player(s)", "", rc.players.length) + " · " + panel.phaseName(rc.s.phase)
                              + " · " + qsTr("opened %1 ago").arg(panel.waited(Math.max(0, Math.floor((panel.now - new Date(rc.s.createdAt)) / 1000))))
                              + (rc.s.forced ? qsTr(" · started short") : "")
                    }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Repeater {
                        model: rc.players
                        delegate: Ticket {
                            required property var modelData
                            pid: modelData
                            tag: modelData === rc.s.host ? qsTr("host") : ""
                            dim: rc.loading.indexOf(modelData) >= 0
                            note: dim ? qsTr("joining…") : (rc.s.teams && rc.s.teams[modelData]) || ""
                            OverlayButton {
                                visible: rc.canKick && panel.isBot(modelData)
                                text: "✕"; destructive: true
                                enabled: overlay.mmBusy === ""
                                onClicked: panel.act("kickbot", "/matchmaking/sessions/" + panel.enc(rc.s.id) + "/kick-bot?user=" + panel.enc(modelData))
                            }
                        }
                    }
                }
                Flow {
                    visible: rc.canKick || rc.canAdd
                    Layout.fillWidth: true
                    spacing: 8
                    Row {
                        visible: rc.canAdd && rc.players.some(id => !panel.isBot(id))
                        spacing: 6
                        OverlayButton { text: "−"; enabled: rc.botCount > 1; onClicked: rc.botCount-- }
                        InkText { text: rc.botCount; kind: "headline"; width: 28; horizontalAlignment: Text.AlignHCenter; anchors.verticalCenter: parent.verticalCenter }
                        OverlayButton { text: "+"; enabled: rc.botCount < 10; onClicked: rc.botCount++ }
                        OverlayButton {
                            text: qsTr("Add %n bot(s)", "", rc.botCount); prominent: true
                            enabled: overlay.mmBusy === ""
                            onClicked: panel.act("addbots", "/matchmaking/sessions/" + panel.enc(rc.s.id) + "/add-bots?bots=" + rc.botCount)
                        }
                    }
                    OverlayButton {
                        visible: rc.canKick && rc.players.some(panel.isBot)
                        destructive: true
                        enabled: overlay.mmBusy === ""
                        readonly property string key: "kickbots" + rc.s.id
                        text: panel.confirmKey === key ? qsTr("Kick all bots? Press again") : qsTr("Kick all bots")
                        onClicked: panel.confirmOr(key, () => panel.act("kickbots", "/matchmaking/sessions/" + panel.enc(rc.s.id) + "/kick-bots"))
                    }
                }
            }
        }
    }

    // A room waiting on "Again!" (mmRematch).
    Component {
        id: rematchCard
        HudCard {
            id: rm
            readonly property var s: parent ? parent.session : ({})
            readonly property var r: s.rematch || ({ users: [] })
            readonly property bool imIn: (r.users || []).some(panel.isMine)
            tint: parent && parent.highlight ? Theme.lime : imIn ? Theme.lime : "transparent"
            heading: parent && parent.highlight ? qsTr("Your room") : ""
            ColumnLayout {
                width: parent.width
                spacing: 10
                RowLayout {
                    Layout.fillWidth: true
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        InkText { text: qsTr("%1: rematch").arg(panel.modeName(rm.s.mode)); kind: "ink"; inkSize: 21 }
                        InkText {
                            kind: "caption"
                            text: qsTr("%n player(s)", "", rm.r.users.length)
                                  + (rm.r.paused ? qsTr(" · starts by itself in %1s at most, before the game closes the lobby").arg(Math.max(0, rm.r.limitSeconds - panel.elapsed())) : "")
                        }
                    }
                    InkText {
                        text: panel.countdownText(Object.assign({}, rm.r, { countdown: true }))
                        color: rm.r.paused || rm.r.held ? Theme.orange : Theme.lime
                        font.weight: Font.Bold
                    }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Repeater {
                        model: rm.r.users
                        delegate: Ticket { required property var modelData; pid: modelData; tag: modelData === rm.s.host ? qsTr("host") : "" }
                    }
                }
                Flow {
                    visible: panel.mm.moderator === true || rm.imIn
                    Layout.fillWidth: true
                    spacing: 8
                    OverlayButton {
                        visible: rm.r.users.length >= 2
                        prominent: true
                        enabled: overlay.mmBusy === ""
                        readonly property string key: "rematch" + rm.s.id
                        readonly property string path: "/matchmaking/rematches/" + panel.enc(rm.s.id) + "/start"
                        text: panel.confirmKey === key ? qsTr("Start with uneven teams? Press again") : qsTr("Start now")
                        onClicked: rm.r.held ? panel.confirmOr(key, () => panel.act("rematch", path)) : panel.act("rematch", path)
                    }
                    OverlayButton {
                        visible: rm.r.paused || (rm.r.pausable && !rm.r.held)
                        enabled: overlay.mmBusy === ""
                        text: rm.r.paused ? qsTr("▶ Resume countdown") : qsTr("⏸ Pause countdown")
                        onClicked: panel.act("rematch", "/matchmaking/rematches/" + panel.enc(rm.s.id) + (rm.r.paused ? "/resume" : "/pause"))
                    }
                }
            }
        }
    }
}
