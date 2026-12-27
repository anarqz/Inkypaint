// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Interactive visual Keyboard + 5-Button Mouse remapper for Gameplay and Menu layers.
Item {
    id: root
    property bool compact: false
    property bool menuLayer: false
    property string selectedControl: ""
    property string hoveredControl: ""
    property string activeCategory: "all"
    property bool addSecondaryMode: false

    implicitHeight: mainCol.implicitHeight + 24
    focus: selectedControl !== ""

    readonly property int rev: app.settings.revision
    readonly property var controlsList: app.settings.kbmControls()

    function colorForKey(colorKey) {
        if (colorKey === "lime") return Theme.lime
        if (colorKey === "magenta") return Theme.magenta
        if (colorKey === "purple") return Theme.purple
        if (colorKey === "orange") return Theme.orange
        return Theme.primaryInk
    }

    function controlById(id) {
        for (var i = 0; i < controlsList.length; i++) {
            if (controlsList[i].id === id) return controlsList[i]
        }
        return null
    }

    function filteredControls() {
        if (activeCategory === "all") return controlsList
        var out = []
        for (var i = 0; i < controlsList.length; i++) {
            if (controlsList[i].category === activeCategory) out.push(controlsList[i])
        }
        return out
    }

    function bindingTokens(controlId) {
        var _r = rev
        var raw = app.settings.kbmBinding(controlId, menuLayer)
        if (!raw || raw === "None") return []
        var parts = raw.split(",")
        var out = []
        for (var i = 0; i < parts.length; i++) {
            var t = parts[i].trim()
            if (t.length > 0 && t !== "None") out.push(t)
        }
        return out
    }

    function controlsForInput(sdlName) {
        var _r = rev
        var out = []
        if (!sdlName) return out
        var target = sdlName.toLowerCase()
        for (var i = 0; i < controlsList.length; i++) {
            var c = controlsList[i]
            var toks = bindingTokens(c.id)
            for (var j = 0; j < toks.length; j++) {
                if (toks[j].toLowerCase() === target) {
                    out.push(c)
                    break
                }
            }
        }
        return out
    }

    function isInputHighlighted(sdlName) {
        var active = hoveredControl !== "" ? hoveredControl : selectedControl
        if (!active || !sdlName) return false
        var toks = bindingTokens(active)
        var target = sdlName.toLowerCase()
        for (var i = 0; i < toks.length; i++) {
            if (toks[i].toLowerCase() === target) return true
        }
        return false
    }

    function assignInput(sdlName) {
        if (!selectedControl || !sdlName) return
        if (addSecondaryMode) {
            var toks = bindingTokens(selectedControl)
            var exists = false
            for (var i = 0; i < toks.length; i++) {
                if (toks[i].toLowerCase() === sdlName.toLowerCase()) { exists = true; break }
            }
            if (!exists) {
                if (toks.length >= 4) toks.pop()
                toks.push(sdlName)
            }
            app.settings.setKbmBinding(selectedControl, menuLayer, toks.join(","))
        } else {
            app.settings.setKbmBinding(selectedControl, menuLayer, sdlName)
        }
        selectedControl = ""
        addSecondaryMode = false
    }

    function handleDiagramClick(sdlName) {
        if (selectedControl !== "") {
            assignInput(sdlName)
            return
        }
        var bound = controlsForInput(sdlName)
        if (bound.length > 0) {
            selectedControl = bound[0].id
            addSecondaryMode = false
            root.forceActiveFocus()
        }
    }

    function formatBindingSummary(controlId) {
        var toks = bindingTokens(controlId)
        if (toks.length === 0) return qsTr("Unbound")
        return toks.join(" / ")
    }

    function rowTotalUnits(rowItems) {
        var sum = 0
        for (var i = 0; i < rowItems.length; i++) sum += rowItems[i].w
        return sum > 0 ? sum : 15.0
    }

    Keys.onPressed: (event) => {
        if (selectedControl === "") return
        if (event.key === Qt.Key_Escape) {
            selectedControl = ""
            addSecondaryMode = false
            event.accepted = true
            return
        }
        if (event.isAutoRepeat) { event.accepted = true; return }
        var name = app.settings.sdlKeyNameForEvent(event.key, event.nativeScanCode, event.modifiers)
        if (name !== "") {
            assignInput(name)
            event.accepted = true
        }
    }

    // Main keyboard layout rows: every row sums to 15.0 proportional units for flush edge-to-edge alignment
    readonly property var kbRows: [
        [
            { l: "Esc", s: "", w: 1.0, disabled: true },
            { l: "", s: "", w: 0.7, spacer: true },
            { l: "F1", s: "F1", w: 1.0 }, { l: "F2", s: "F2", w: 1.0 }, { l: "F3", s: "F3", w: 1.0 }, { l: "F4", s: "F4", w: 1.0 },
            { l: "", s: "", w: 0.65, spacer: true },
            { l: "F5", s: "F5", w: 1.0 }, { l: "F6", s: "F6", w: 1.0 }, { l: "F7", s: "F7", w: 1.0 }, { l: "F8", s: "F8", w: 1.0 },
            { l: "", s: "", w: 0.65, spacer: true },
            { l: "F9", s: "F9", w: 1.0 }, { l: "F10", s: "F10", w: 1.0 }, { l: "F11", s: "F11", w: 1.0 }, { l: "F12", s: "F12", w: 1.0 }
        ],
        [
            { l: "`", s: "`", w: 1.0 }, { l: "1", s: "1", w: 1.0 }, { l: "2", s: "2", w: 1.0 }, { l: "3", s: "3", w: 1.0 },
            { l: "4", s: "4", w: 1.0 }, { l: "5", s: "5", w: 1.0 }, { l: "6", s: "6", w: 1.0 }, { l: "7", s: "7", w: 1.0 },
            { l: "8", s: "8", w: 1.0 }, { l: "9", s: "9", w: 1.0 }, { l: "0", s: "0", w: 1.0 }, { l: "-", s: "-", w: 1.0 },
            { l: "=", s: "=", w: 1.0 }, { l: "Bksp", s: "Backspace", w: 2.0 }
        ],
        [
            { l: "Tab", s: "Tab", w: 1.5 }, { l: "Q", s: "Q", w: 1.0 }, { l: "W", s: "W", w: 1.0 }, { l: "E", s: "E", w: 1.0 },
            { l: "R", s: "R", w: 1.0 }, { l: "T", s: "T", w: 1.0 }, { l: "Y", s: "Y", w: 1.0 }, { l: "U", s: "U", w: 1.0 },
            { l: "I", s: "I", w: 1.0 }, { l: "O", s: "O", w: 1.0 }, { l: "P", s: "P", w: 1.0 }, { l: "[", s: "[", w: 1.0 },
            { l: "]", s: "]", w: 1.0 }, { l: "\\", s: "\\", w: 1.5 }
        ],
        [
            { l: "Caps", s: "CapsLock", w: 1.75 }, { l: "A", s: "A", w: 1.0 }, { l: "S", s: "S", w: 1.0 }, { l: "D", s: "D", w: 1.0 },
            { l: "F", s: "F", w: 1.0 }, { l: "G", s: "G", w: 1.0 }, { l: "H", s: "H", w: 1.0 }, { l: "J", s: "J", w: 1.0 },
            { l: "K", s: "K", w: 1.0 }, { l: "L", s: "L", w: 1.0 }, { l: ";", s: ";", w: 1.0 }, { l: "'", s: "'", w: 1.0 },
            { l: "Enter", s: "Return", w: 2.25 }
        ],
        [
            { l: "LShift", s: "Left Shift", w: 2.25 }, { l: "Z", s: "Z", w: 1.0 }, { l: "X", s: "X", w: 1.0 }, { l: "C", s: "C", w: 1.0 },
            { l: "V", s: "V", w: 1.0 }, { l: "B", s: "B", w: 1.0 }, { l: "N", s: "N", w: 1.0 }, { l: "M", s: "M", w: 1.0 },
            { l: ",", s: ",", w: 1.0 }, { l: ".", s: ".", w: 1.0 }, { l: "/", s: "/", w: 1.0 },
            { l: "RShift", s: "Right Shift", w: 1.75 }, { l: "↑", s: "Up", w: 1.0 }
        ],
        [
            { l: "LCtrl", s: "Left Ctrl", w: 1.25 }, { l: "Win", s: "Left GUI", w: 1.15 }, { l: "LAlt", s: "Left Alt", w: 1.25 },
            { l: "Space", s: "Space", w: 5.7 },
            { l: "RAlt", s: "Right Alt", w: 1.25 }, { l: "RCtrl", s: "Right Ctrl", w: 1.4 },
            { l: "←", s: "Left", w: 1.0 }, { l: "↓", s: "Down", w: 1.0 }, { l: "→", s: "Right", w: 1.0 }
        ]
    ]

    HudPlate { anchors.fill: parent; fill: Theme.night; cut: 10 }

    ColumnLayout {
        id: mainCol
        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 14 }
        spacing: 12

        // Header bar: Layer switcher + Reset
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                InkText {
                    text: qsTr("Keyboard & Mouse Layout")
                    font.weight: Font.Bold
                    font.pixelSize: 15
                }
                InkText {
                    text: qsTr("Click any Switch action below — or click any key / mouse button on the diagram — to remap.")
                    kind: "caption"
                    Layout.fillWidth: true
                }
            }
            RowLayout {
                spacing: 6
                InkButton {
                    text: qsTr("Gameplay")
                    prominent: !root.menuLayer
                    onClicked: { root.menuLayer = false; root.selectedControl = ""; root.addSecondaryMode = false }
                }
                InkButton {
                    text: qsTr("Menus")
                    prominent: root.menuLayer
                    onClicked: { root.menuLayer = true; root.selectedControl = ""; root.addSecondaryMode = false }
                }
            }
            InkButton {
                text: qsTr("Reset Layer")
                onClicked: {
                    app.settings.resetKbmBindings(root.menuLayer)
                    root.selectedControl = ""
                    root.addSecondaryMode = false
                }
            }
        }

        // Active capture / listening banner (appears when an action is selected)
        Rectangle {
            visible: root.selectedControl !== ""
            Layout.fillWidth: true
            implicitHeight: captureRow.implicitHeight + 16
            radius: 8
            color: Qt.rgba(Theme.lime.r, Theme.lime.g, Theme.lime.b, 0.14)
            border.color: Theme.lime
            border.width: 2

            RowLayout {
                id: captureRow
                anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; leftMargin: 12; rightMargin: 12 }
                spacing: 8
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    InkText {
                        readonly property var c: root.controlById(root.selectedControl)
                        text: c ? (root.addSecondaryMode
                                   ? qsTr("Adding secondary bind for %1 — press any key, or click/scroll on the mouse pad or diagram").arg(c.label)
                                   : qsTr("Rebinding %1 — press any key, or click/scroll on the diagram or mouse pad").arg(c.label))
                                : ""
                        font.weight: Font.Bold
                        color: Theme.lime
                        Layout.fillWidth: true
                    }
                    InkText {
                        text: qsTr("Press Esc to cancel · Current: %1").arg(root.formatBindingSummary(root.selectedControl))
                        kind: "caption"
                        Layout.fillWidth: true
                    }
                }
                Rectangle {
                    Layout.preferredWidth: 162
                    Layout.preferredHeight: 34
                    radius: 6
                    color: capturePadArea.containsMouse ? Qt.rgba(Theme.magenta.r, Theme.magenta.g, Theme.magenta.b, 0.35) : Theme.panelRaised
                    border.color: Theme.magenta
                    border.width: 1
                    InkText {
                        anchors.centerIn: parent
                        text: qsTr("Click / Scroll Mouse")
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                        color: Theme.text
                    }
                    MouseArea {
                        id: capturePadArea
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton | Qt.BackButton | Qt.ForwardButton
                        onPressed: (mouse) => {
                            if (mouse.button === Qt.LeftButton) root.assignInput("Mouse Left")
                            else if (mouse.button === Qt.RightButton) root.assignInput("Mouse Right")
                            else if (mouse.button === Qt.MiddleButton) root.assignInput("Mouse Middle")
                            else if (mouse.button === Qt.BackButton) root.assignInput("Mouse X1")
                            else if (mouse.button === Qt.ForwardButton) root.assignInput("Mouse X2")
                        }
                        onWheel: (wheel) => {
                            if (wheel.angleDelta.y > 0) root.assignInput("Wheel Up")
                            else if (wheel.angleDelta.y < 0) root.assignInput("Wheel Down")
                            wheel.accepted = true
                        }
                    }
                }
                InkButton {
                    text: root.addSecondaryMode ? qsTr("Replace") : qsTr("+ Add Alt")
                    onClicked: root.addSecondaryMode = !root.addSecondaryMode
                }
                InkButton {
                    text: qsTr("Clear")
                    onClicked: {
                        app.settings.setKbmBinding(root.selectedControl, root.menuLayer, "None")
                        root.selectedControl = ""
                        root.addSecondaryMode = false
                    }
                }
                InkButton {
                    text: qsTr("Cancel")
                    onClicked: { root.selectedControl = ""; root.addSecondaryMode = false }
                }
            }
        }

        // CENTERPIECE: Interactive Keyboard + 5-Button Mouse Visual Diagram
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: diagramGrid.implicitHeight + 24
            radius: 12
            color: Theme.inset
            border.color: Theme.rim
            border.width: 1

            GridLayout {
                id: diagramGrid
                anchors { left: parent.left; right: parent.right; top: parent.top; margins: 12 }
                columns: root.compact ? 1 : 2
                columnSpacing: 14
                rowSpacing: 14

                // ---- LEFT: Full Interactive QWERTY Keyboard (gets all remaining horizontal space!) ----
                Rectangle {
                    id: kbChassis
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumWidth: root.compact ? 0 : 480
                    implicitHeight: kbCol.implicitHeight + 20
                    radius: 10
                    color: Theme.insetDeep
                    border.color: Theme.insetBorder
                    border.width: 1
                    clip: true

                    Column {
                        id: kbCol
                        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
                        spacing: 5
                        readonly property real keyGap: 4
                        readonly property real keyH: 42

                        Repeater {
                            model: root.kbRows
                            delegate: Row {
                                id: keyRow
                                required property var modelData
                                required property int index
                                spacing: kbCol.keyGap
                                readonly property real rowH: index === 0 ? 32 : kbCol.keyH
                                readonly property real totalU: root.rowTotalUnits(modelData)
                                readonly property real usableW: Math.max(120, kbCol.width - (modelData.length - 1) * kbCol.keyGap)

                                Repeater {
                                    model: keyRow.modelData
                                    delegate: Item {
                                        id: keySlot
                                        required property var modelData
                                        readonly property bool isSpacer: modelData.spacer === true
                                        readonly property bool isDisabled: modelData.disabled === true
                                        readonly property string sdlName: modelData.s || ""
                                        readonly property var boundControls: (isSpacer || isDisabled) ? [] : root.controlsForInput(sdlName)
                                        readonly property bool hasBind: boundControls.length > 0
                                        readonly property bool highlighted: !isSpacer && !isDisabled && root.isInputHighlighted(sdlName)
                                        readonly property color accentColor: hasBind ? root.colorForKey(boundControls[0].colorKey) : Theme.rim

                                        width: Math.max(4, keyRow.usableW * (modelData.w / keyRow.totalU))
                                        height: keyRow.rowH

                                        Rectangle {
                                            visible: !keySlot.isSpacer
                                            anchors.fill: parent
                                            radius: 6
                                            color: keySlot.isDisabled ? Theme.keyDisabled
                                                 : keySlot.highlighted ? Qt.rgba(keySlot.accentColor.r, keySlot.accentColor.g, keySlot.accentColor.b, 0.36)
                                                 : keyMouse.containsMouse ? Theme.keyHover
                                                 : keySlot.hasBind ? Qt.rgba(keySlot.accentColor.r, keySlot.accentColor.g, keySlot.accentColor.b, 0.16)
                                                 : Theme.keyFace
                                            border.color: keySlot.highlighted ? Theme.lime
                                                        : keyMouse.containsMouse ? Theme.text
                                                        : keySlot.hasBind ? keySlot.accentColor
                                                        : Theme.keyEdge
                                            border.width: (keySlot.highlighted || keySlot.hasBind) ? 1.5 : 1

                                            // Subtle top keycap shine & bottom tactile bevel
                                            Rectangle {
                                                anchors { left: parent.left; right: parent.right; top: parent.top; margins: 2 }
                                                height: 1
                                                color: Qt.rgba(1, 1, 1, 0.06)
                                            }
                                            Rectangle {
                                                anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: 1 }
                                                height: 3
                                                radius: 2
                                                color: Qt.rgba(0, 0, 0, 0.38)
                                            }

                                            // Physical key legend (top-left)
                                            Text {
                                                anchors { left: parent.left; top: parent.top; leftMargin: 4; topMargin: 2 }
                                                text: keySlot.modelData.l
                                                color: keySlot.isDisabled ? Theme.tertiary : (keySlot.hasBind ? Theme.text : Theme.secondary)
                                                font.family: Theme.family
                                                font.pixelSize: keySlot.width < 34 ? 9 : 10
                                                font.weight: Font.DemiBold
                                                elide: Text.ElideRight
                                                width: parent.width - 6
                                            }

                                            // Crisp Switch action badge pill (bottom-center)
                                            Rectangle {
                                                visible: keySlot.hasBind
                                                anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: 5 }
                                                width: Math.min(parent.width - 4, Math.max(20, badgeTxt.implicitWidth + 8))
                                                height: 16
                                                radius: 4
                                                color: keySlot.accentColor
                                                Text {
                                                    id: badgeTxt
                                                    anchors.centerIn: parent
                                                    text: keySlot.hasBind
                                                          ? (keySlot.boundControls.length > 1
                                                             ? keySlot.boundControls[0].shortBadge + "+"
                                                             : keySlot.boundControls[0].shortBadge)
                                                          : ""
                                                    color: Theme.luminance(keySlot.accentColor) > 0.45 ? "#120f1c" : "#ffffff"
                                                    font.family: Theme.family
                                                    font.pixelSize: 9
                                                    font.weight: Font.Black
                                                }
                                            }

                                            MouseArea {
                                                id: keyMouse
                                                anchors.fill: parent
                                                enabled: !keySlot.isSpacer && !keySlot.isDisabled
                                                hoverEnabled: true
                                                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                                                onClicked: root.handleDiagramClick(keySlot.sdlName)
                                            }
                                            ToolTip.visible: keyMouse.containsMouse && !keySlot.isSpacer && !keySlot.isDisabled
                                            ToolTip.delay: 250
                                            ToolTip.text: {
                                                if (!keySlot.hasBind) return keySlot.sdlName + " — " + qsTr("Unbound")
                                                var names = []
                                                for (var i = 0; i < keySlot.boundControls.length; i++) names.push(keySlot.boundControls[i].label)
                                                return keySlot.sdlName + " → " + names.join(", ")
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // ---- RIGHT: Compact Fixed-Width 5-Button Gaming Mouse Graphic ----
                Rectangle {
                    id: mouseStage
                    Layout.fillWidth: root.compact
                    Layout.fillHeight: true
                    Layout.preferredWidth: 214
                    Layout.minimumWidth: 214
                    Layout.maximumWidth: root.compact ? 10000 : 214
                    implicitHeight: 280
                    radius: 10
                    color: Theme.insetDeep
                    border.color: Theme.insetBorder
                    border.width: 1

                    component MouseZone: Rectangle {
                        id: mz
                        property string sdlName: ""
                        property string legend: ""
                        readonly property var boundControls: root.controlsForInput(sdlName)
                        readonly property bool hasBind: boundControls.length > 0
                        readonly property bool highlighted: root.isInputHighlighted(sdlName)
                        readonly property color accentColor: hasBind ? root.colorForKey(boundControls[0].colorKey) : Theme.rim

                        color: highlighted ? Qt.rgba(accentColor.r, accentColor.g, accentColor.b, 0.40)
                             : mzArea.containsMouse ? Theme.zoneHover
                             : hasBind ? Qt.rgba(accentColor.r, accentColor.g, accentColor.b, 0.20)
                             : Theme.zone
                        border.color: highlighted ? Theme.lime
                                    : mzArea.containsMouse ? Theme.text
                                    : hasBind ? accentColor
                                    : Theme.zoneEdge
                        border.width: (highlighted || hasBind) ? 1.5 : 1

                        Column {
                            anchors.centerIn: parent
                            spacing: 2
                            Text {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: mz.legend
                                color: mz.hasBind ? Theme.text : Theme.secondary
                                font.family: Theme.family
                                font.pixelSize: 10
                                font.weight: Font.DemiBold
                            }
                            Rectangle {
                                visible: mz.hasBind
                                anchors.horizontalCenter: parent.horizontalCenter
                                width: Math.max(20, mzBadge.implicitWidth + 8)
                                height: 16
                                radius: 4
                                color: mz.accentColor
                                Text {
                                    id: mzBadge
                                    anchors.centerIn: parent
                                    text: mz.hasBind
                                          ? (mz.boundControls.length > 1
                                             ? mz.boundControls[0].shortBadge + "+"
                                             : mz.boundControls[0].shortBadge)
                                          : ""
                                    color: Theme.luminance(mz.accentColor) > 0.45 ? "#120f1c" : "#ffffff"
                                    font.family: Theme.family
                                    font.pixelSize: 9
                                    font.weight: Font.Black
                                }
                            }
                        }

                        MouseArea {
                            id: mzArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.handleDiagramClick(mz.sdlName)
                        }
                        ToolTip.visible: mzArea.containsMouse
                        ToolTip.delay: 250
                        ToolTip.text: {
                            if (!mz.hasBind) return mz.sdlName + " — " + qsTr("Unbound")
                            var names = []
                            for (var i = 0; i < mz.boundControls.length; i++) names.push(mz.boundControls[i].label)
                            return mz.sdlName + " → " + names.join(", ")
                        }
                    }

                    Item {
                        anchors.centerIn: parent
                        width: 184
                        height: 252

                        // Mouse chassis silhouette
                        Rectangle {
                            x: 24; y: 6
                            width: 152; height: 240
                            radius: 68
                            color: Theme.device
                            border.color: Theme.deviceEdge
                            border.width: 2

                            // Left Click (Mouse Left)
                            MouseZone {
                                x: 8; y: 8
                                width: 54; height: 96
                                radius: 26
                                sdlName: "Mouse Left"
                                legend: "LMB"
                            }

                            // Right Click (Mouse Right)
                            MouseZone {
                                x: 90; y: 8
                                width: 54; height: 96
                                radius: 26
                                sdlName: "Mouse Right"
                                legend: "RMB"
                            }

                            // Center Scroll Wheel housing
                            Rectangle {
                                x: 64; y: 12
                                width: 24; height: 92
                                radius: 10
                                color: Theme.deviceWell
                                border.color: Theme.deviceWellEdge
                                border.width: 1

                                MouseZone {
                                    x: 2; y: 2; width: 20; height: 26; radius: 7
                                    sdlName: "Wheel Up"
                                    legend: "▲"
                                }
                                MouseZone {
                                    x: 2; y: 31; width: 20; height: 30; radius: 5
                                    sdlName: "Mouse Middle"
                                    legend: "M3"
                                }
                                MouseZone {
                                    x: 2; y: 64; width: 20; height: 26; radius: 7
                                    sdlName: "Wheel Down"
                                    legend: "▼"
                                }
                            }

                            // Palm rest emblem + mode badge
                            Rectangle {
                                anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: 34 }
                                width: 88; height: 42
                                radius: 10
                                color: Qt.rgba(Theme.primaryInk.r, Theme.primaryInk.g, Theme.primaryInk.b, 0.08)
                                border.color: Qt.rgba(Theme.primaryInk.r, Theme.primaryInk.g, Theme.primaryInk.b, 0.25)
                                Column {
                                    anchors.centerIn: parent
                                    spacing: 1
                                    Text {
                                        anchors.horizontalCenter: parent.horizontalCenter
                                        text: qsTr("MOUSE")
                                        color: Theme.secondary
                                        font.family: Theme.family
                                        font.pixelSize: 10
                                        font.weight: Font.Bold
                                        font.letterSpacing: 1.5
                                    }
                                    Text {
                                        anchors.horizontalCenter: parent.horizontalCenter
                                        text: app.settings.value("native_mouse_camera") !== "0" ? qsTr("Native Cam") : qsTr("Gyro Aim")
                                        color: Theme.lime
                                        font.family: Theme.family
                                        font.pixelSize: 9
                                        font.weight: Font.DemiBold
                                    }
                                }
                            }

                            // Bottom ink LED accent
                            Rectangle {
                                anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: 10 }
                                width: 58; height: 4; radius: 2
                                color: Theme.magenta
                                opacity: 0.78
                            }
                        }

                        // Side thumb buttons along left flank (M5 Forward / M4 Back)
                        MouseZone {
                            x: 0; y: 112
                            width: 36; height: 42
                            radius: 7
                            sdlName: "Mouse X2"
                            legend: "M5"
                        }
                        MouseZone {
                            x: 0; y: 160
                            width: 36; height: 42
                            radius: 7
                            sdlName: "Mouse X1"
                            legend: "M4"
                        }
                    }
                }
            }
        }

        // Category filter bar for the action chips below
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Repeater {
                model: [
                    { id: "all", label: qsTr("All Controls"), color: Theme.text },
                    { id: "combat", label: qsTr("Combat & Triggers"), color: Theme.lime },
                    { id: "face", label: qsTr("Face Buttons"), color: Theme.magenta },
                    { id: "move", label: qsTr("Sticks"), color: Theme.purple },
                    { id: "system", label: qsTr("D-Pad & System"), color: Theme.orange }
                ]
                delegate: Rectangle {
                    id: catPill
                    required property var modelData
                    readonly property bool active: root.activeCategory === modelData.id
                    implicitWidth: catRow.implicitWidth + 18
                    implicitHeight: 28
                    radius: 14
                    color: active ? Qt.rgba(modelData.color.r, modelData.color.g, modelData.color.b, 0.22)
                                  : (catMouse.containsMouse ? Theme.panelRaised : Theme.panel)
                    border.color: active ? modelData.color : Theme.glassBorder
                    border.width: active ? 1.5 : 1
                    Row {
                        id: catRow
                        anchors.centerIn: parent
                        spacing: 6
                        Rectangle {
                            visible: catPill.modelData.id !== "all"
                            anchors.verticalCenter: parent.verticalCenter
                            width: 7; height: 7; radius: 3.5
                            color: catPill.modelData.color
                        }
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: catPill.modelData.label
                            color: catPill.active ? Theme.text : Theme.secondary
                            font.family: Theme.family
                            font.pixelSize: 11
                            font.weight: catPill.active ? Font.Bold : Font.DemiBold
                        }
                    }
                    MouseArea {
                        id: catMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.activeCategory = catPill.modelData.id
                    }
                }
            }
            Item { Layout.fillWidth: true }
        }

        // Action Binding Grid (4 columns for wide, non-truncated binding labels)
        GridLayout {
            Layout.fillWidth: true
            columns: root.compact ? 2 : 4
            columnSpacing: 8
            rowSpacing: 8

            Repeater {
                model: root.filteredControls()
                delegate: Rectangle {
                    id: chip
                    required property var modelData
                    readonly property color accent: root.colorForKey(modelData.colorKey)
                    readonly property bool isSelected: root.selectedControl === modelData.id
                    readonly property string bindText: root.rev >= 0 ? root.formatBindingSummary(modelData.id) : ""
                    Layout.fillWidth: true
                    implicitHeight: 50
                    radius: 8
                    color: isSelected ? Qt.rgba(accent.r, accent.g, accent.b, 0.28)
                         : chipArea.containsMouse ? Theme.panelRaised
                         : Theme.panel
                    border.color: isSelected ? Theme.lime
                                : chipArea.containsMouse ? accent
                                : Theme.glassBorder
                    border.width: isSelected ? 2 : 1

                    RowLayout {
                        anchors { fill: parent; leftMargin: 8; rightMargin: 8; topMargin: 5; bottomMargin: 5 }
                        spacing: 8
                        Rectangle {
                            Layout.preferredWidth: 34
                            Layout.preferredHeight: 26
                            radius: 5
                            color: chip.accent
                            Text {
                                anchors.centerIn: parent
                                text: chip.modelData.shortBadge
                                color: Theme.luminance(chip.accent) > 0.45 ? "#120f1c" : "#ffffff"
                                font.family: Theme.family
                                font.pixelSize: 11
                                font.weight: Font.Black
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1
                            Text {
                                Layout.fillWidth: true
                                text: chip.modelData.label
                                color: Theme.text
                                font.family: Theme.family
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                text: chip.isSelected ? qsTr("Press key / mouse…") : chip.bindText
                                color: chip.isSelected ? Theme.lime : (chip.bindText === qsTr("Unbound") ? Theme.tertiary : Theme.secondary)
                                font.family: Theme.mono
                                font.pixelSize: 10
                                elide: Text.ElideRight
                            }
                        }
                    }

                    MouseArea {
                        id: chipArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onEntered: root.hoveredControl = chip.modelData.id
                        onExited: if (root.hoveredControl === chip.modelData.id) root.hoveredControl = ""
                        onClicked: {
                            if (root.selectedControl === chip.modelData.id) {
                                root.selectedControl = ""
                                root.addSecondaryMode = false
                            } else {
                                root.selectedControl = chip.modelData.id
                                root.addSecondaryMode = false
                                root.forceActiveFocus()
                            }
                        }
                    }
                }
            }
        }
    }
}
