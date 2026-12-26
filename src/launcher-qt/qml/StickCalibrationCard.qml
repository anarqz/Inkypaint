// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Joystick calibration: rotate each stick of the connected pad to record how far it
// reaches in every direction, preview the recorded boundary against the circular gate
// and the deadzones, then store it beside the settings file. The runtime's input poll
// applies it while playing (dm/pc/aot/runtime/stick_calibration.{h,cpp}, the same code
// that collects here).
Item {
    id: card
    property bool compact: false
    implicitHeight: col.implicitHeight

    readonly property bool havePads: stickCalibration.controllers.length > 0
    readonly property string phase: stickCalibration.phase
    // Which stick the preview shows: the one being collected, else the last chosen.
    property bool previewLeft: true
    readonly property bool showLeft: phase === "left" ? true : phase === "right" ? false : previewLeft
    property bool saveFailed: false

    // The runtime reads <titleId>.stickcal beside this settings file.
    Binding {
        target: stickCalibration
        property: "settingsPath"
        value: app.settings.path
    }
    onVisibleChanged: if (visible) stickCalibration.refreshPads()

    function repaint() { viz.requestPaint() }
    Connections {
        target: stickCalibration
        function onStateChanged() { card.repaint() }
        function onRawChanged() { card.repaint() }
        function onProfileChanged() { card.repaint() }
        function onControllerChanged() { card.repaint() }
    }
    Component.onCompleted: card.repaint()

    ColumnLayout {
        id: col
        width: parent.width
        spacing: 10

        // ---------------------------------------------------------- controller
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            InkText { text: qsTr("Controller"); kind: "headline" }
            InkChoice {
                Layout.fillWidth: true
                Layout.maximumWidth: 320
                visible: card.havePads
                options: {
                    const out = []
                    const pads = stickCalibration.controllers
                    for (let i = 0; i < pads.length; ++i) {
                        const label = pads[i].name !== "" ? pads[i].name : qsTr("Controller %1").arg(i + 1)
                        out.push({ value: String(i), label: label })
                    }
                    return out
                }
                current: String(stickCalibration.controllerIndex)
                onPicked: (value) => { stickCalibration.selectController(Number(value)); card.saveFailed = false }
            }
            InkText {
                visible: !card.havePads
                text: qsTr("No controller is connected. Plug one in and it appears here.")
                kind: "secondary"
                Layout.fillWidth: true
            }
        }

        Banner {
            visible: card.saveFailed
            text: qsTr("The calibration could not be saved.")
            Layout.fillWidth: true
        }

        // ------------------------------------------------------- visualization
        // A fixed-size square, so a window resize stops costing anything once it reaches
        // the cap; the paint itself is a 32-point polygon and a few arcs (the launcher
        // README's Canvas warning is about size-following art like the halftone, not a
        // bounded live plot), and it repaints only on data or size changes.
        Canvas {
            id: viz
            readonly property real side: Math.min(card.width, 300)
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: side
            Layout.preferredHeight: side
            onWidthChanged: card.repaint()
            onHeightChanged: card.repaint()
            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                const cx = width / 2
                const cy = height / 2
                const r = Math.min(width, height) / 2 - 16
                // A raw stick reaches sqrt(2) in the corners, so the unit gate is drawn
                // at r / 1.45 and boundary, deadzones and raw point scale with it.
                const u = r / 1.45
                const ring = (radius, color, dash) => {
                    ctx.save()
                    ctx.strokeStyle = color
                    ctx.lineWidth = 1.5
                    if (dash) ctx.setLineDash([5, 5])
                    ctx.beginPath()
                    ctx.arc(cx, cy, radius, 0, Math.PI * 2)
                    ctx.stroke()
                    ctx.restore()
                }
                // The gate the game expects (the unit circle).
                ring(u, Qt.rgba(1, 1, 1, 0.30), false)
                // The deadzones this profile applies (they replace the global one).
                const inner = stickCalibration.deadzoneRadius(true)
                const outer = stickCalibration.deadzoneRadius(false)
                if (inner > 0) ring(u * inner, "#ffb066", true)
                if (outer > 0) ring(u * outer, "#c79bff", true)
                // The measured boundary of the shown stick.
                const pts = stickCalibration.boundary(card.showLeft)
                if (pts.length > 1) {
                    ctx.save()
                    ctx.beginPath()
                    for (let i = 0; i < pts.length; ++i) {
                        const px = cx + pts[i].x * u
                        const py = cy - pts[i].y * u
                        if (i === 0) ctx.moveTo(px, py)
                        else ctx.lineTo(px, py)
                    }
                    ctx.closePath()
                    ctx.fillStyle = Qt.rgba(0.55, 0.83, 0.25, 0.16)
                    ctx.fill()
                    ctx.strokeStyle = "#a4e34a"
                    ctx.lineWidth = 2
                    ctx.stroke()
                    ctx.fillStyle = "#a4e34a"
                    for (let i = 0; i < pts.length; ++i) {
                        ctx.beginPath()
                        ctx.arc(cx + pts[i].x * u, cy - pts[i].y * u, 2.5, 0, Math.PI * 2)
                        ctx.fill()
                    }
                    ctx.restore()
                }
                // Where the stick actually is while collecting.
                if (stickCalibration.rawVisible) {
                    const px = cx + stickCalibration.rawX * u
                    const py = cy - stickCalibration.rawY * u
                    ctx.save()
                    ctx.fillStyle = "#ffffff"
                    ctx.beginPath()
                    ctx.arc(px, py, 5, 0, Math.PI * 2)
                    ctx.fill()
                    ctx.strokeStyle = "#16112b"
                    ctx.lineWidth = 1.5
                    ctx.stroke()
                    ctx.restore()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            visible: !stickCalibration.collecting && card.phase !== "review"
            InkButton {
                text: qsTr("Left")
                enabled: card.havePads && !card.showLeft
                onClicked: card.previewLeft = true
            }
            InkButton {
                text: qsTr("Right")
                enabled: card.havePads && card.showLeft
                onClicked: card.previewLeft = false
            }
            InkText {
                Layout.fillWidth: true
                kind: "caption"
                text: qsTr("Dashed: deadzones. Solid circle: the gate the game expects.")
            }
        }

        // ------------------------------------------------------------ status
        InkText {
            Layout.fillWidth: true
            text: {
                if (!card.havePads) return qsTr("No controller is connected.")
                if (card.phase === "left") return qsTr("Rotate the left stick in wide circles until every sector is filled.")
                if (card.phase === "right") return qsTr("Now the right stick: rotate it in wide circles too.")
                if (card.phase === "review") {
                    if (stickCalibration.leftSavable && stickCalibration.rightSavable)
                        return qsTr("Both sticks recorded. Save to store the profile.")
                    if (stickCalibration.leftSavable || stickCalibration.rightSavable)
                        return qsTr("Only the sticks with a full sweep are replaced; the others keep their stored data.")
                    if (stickCalibration.hasProfile)
                        return qsTr("Nothing new was recorded. Saving keeps the stored profile and applies your changes.")
                    return qsTr("Not enough of the sticks' range was recorded. Start again and rotate further.")
                }
                return qsTr("Record how far each stick reaches in every direction, then save. The game uses the result while playing.")
            }
        }

        // Coverage of the sweep in progress (the 32 sectors of stickcal::kSamples).
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            visible: stickCalibration.collecting
            InkText {
                text: qsTr("%1 / %2 sectors")
                    .arg(card.showLeft ? stickCalibration.leftCovered : stickCalibration.rightCovered)
                    .arg(stickCalibration.sampleCount)
                font.family: Theme.mono
                font.weight: Font.DemiBold
            }
            Item {
                Layout.fillWidth: true
                implicitHeight: 8
                Rectangle {
                    anchors.fill: parent
                    radius: 4
                    color: Qt.rgba(1, 1, 1, 0.16)
                }
                Rectangle {
                    width: parent.width * Math.min(1, (card.showLeft ? stickCalibration.leftCovered : stickCalibration.rightCovered) / stickCalibration.sampleCount)
                    height: parent.height
                    radius: 4
                    color: Theme.lime
                    Behavior on width { NumberAnimation { duration: 120 } }
                }
            }
        }

        // ----------------------------------------------------------- actions
        RowLayout {
            spacing: 8
            InkButton {
                visible: card.phase === "idle"
                text: qsTr("Start calibration")
                prominent: true
                enabled: card.havePads
                onClicked: { stickCalibration.start(); card.saveFailed = false }
            }
            InkButton {
                visible: stickCalibration.collecting
                text: card.phase === "left" ? qsTr("Next: right stick") : qsTr("Finish")
                prominent: true
                onClicked: stickCalibration.next()
            }
            InkButton {
                visible: stickCalibration.collecting
                text: qsTr("Retry")
                onClicked: stickCalibration.retry()
            }
            InkButton {
                visible: stickCalibration.collecting || card.phase === "review"
                text: qsTr("Cancel")
                destructive: true
                onClicked: { stickCalibration.cancel(); card.saveFailed = false }
            }
            InkButton {
                visible: card.phase === "review"
                text: qsTr("Save")
                prominent: true
                enabled: stickCalibration.canSave
                onClicked: card.saveFailed = !stickCalibration.save()
            }
        }

        // ------------------------------------------------------------ profile
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6
            visible: card.phase === "review" || stickCalibration.hasProfile

            InkText { text: qsTr("Profile"); kind: "headline" }

            RowLayout {
                spacing: 8
                InkText { text: qsTr("Left stick"); Layout.preferredWidth: 110 }
                InkSwitch {
                    Accessible.name: qsTr("Left stick")
                    checked: stickCalibration.leftEnabled
                    onToggled: stickCalibration.setLeftEnabled(checked)
                }
                InkText { text: qsTr("Right stick"); Layout.preferredWidth: 110 }
                InkSwitch {
                    Accessible.name: qsTr("Right stick")
                    checked: stickCalibration.rightEnabled
                    onToggled: stickCalibration.setRightEnabled(checked)
                }
            }

            RowLayout {
                spacing: 8
                InkText { text: qsTr("Inner deadzone"); Layout.preferredWidth: 110 }
                InkSlider {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 220
                    from: 0; to: 0.5; stepSize: 0.01
                    value: stickCalibration.innerDeadzone
                    onMoved: stickCalibration.setInnerDeadzone(value)
                }
                InkText {
                    Layout.preferredWidth: 44
                    horizontalAlignment: Text.AlignRight
                    font.family: Theme.mono
                    font.weight: Font.DemiBold
                    text: stickCalibration.innerDeadzone.toFixed(2)
                }
            }

            RowLayout {
                spacing: 8
                InkText { text: qsTr("Outer deadzone"); Layout.preferredWidth: 110 }
                InkSlider {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 220
                    from: 0; to: 0.5; stepSize: 0.01
                    value: stickCalibration.outerDeadzone
                    onMoved: stickCalibration.setOuterDeadzone(value)
                }
                InkText {
                    Layout.preferredWidth: 44
                    horizontalAlignment: Text.AlignRight
                    font.family: Theme.mono
                    font.weight: Font.DemiBold
                    text: stickCalibration.outerDeadzone.toFixed(2)
                }
            }

            InkText {
                Layout.fillWidth: true
                kind: "caption"
                text: qsTr("A calibrated controller uses these deadzones instead of the global stick deadzone, so nothing is applied twice.")
            }

            InkButton {
                text: qsTr("Delete profile")
                destructive: true
                onClicked: { stickCalibration.resetProfile(); card.saveFailed = false }
            }
        }
    }
}
