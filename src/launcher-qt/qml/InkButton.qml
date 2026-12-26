// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Launcher actions share the same cut-corner surface and focus indicator.
Button {
    id: control
    property bool prominent: false
    property color tint: destructive ? Theme.destructive : Theme.highlight
    property bool large: false
    property bool destructive: false
    property string iconText: "" // a glyph before the text
    property string iconName: ""
    property bool onInk: false
    property bool raised: false
    property real cornerCut: large ? 12 : 8
    property real edgeLighten: 1.25
    font.family: Theme.family
    font.pixelSize: large ? 18 : 14
    font.weight: prominent ? Font.Bold : Font.DemiBold
    leftPadding: large ? 26 : 16
    rightPadding: large ? 26 : 16
    topPadding: large ? 13 : 8
    bottomPadding: large ? 13 : 8
    hoverEnabled: true
    focusPolicy: Qt.StrongFocus
    readonly property color actionFill: down ? Qt.darker(tint, 1.2) : hovered ? Qt.lighter(tint, 1.12) : tint
    readonly property bool darkText: prominent && !Theme.glossy && Theme.luminance(actionFill) > (Theme.glass ? 0.35 : 0.18)
    readonly property bool glossyLit: Theme.glossy && enabled && (hovered || down || activeFocus || visualFocus || focus)

    function mix(a, b, t) {
        return Qt.rgba(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t)
    }
    readonly property color glossyTopBase: prominent ? mix(Theme.glossyButtonTop, tint, 0.52)
        : destructive ? mix(Theme.glossyButtonTop, Theme.destructive, 0.36)
        : mix(Theme.glossyButtonTop, Theme.purple, 0.26)
    readonly property color glossyBottomBase: prominent ? mix(Theme.glossyButtonBottom, tint, 0.35)
        : destructive ? mix(Theme.glossyButtonBottom, Theme.destructive, 0.38)
        : Theme.glossyButtonBottom
    readonly property color glossyHoverTopBase: prominent ? mix(Theme.glossyButtonTop, Qt.lighter(tint, 1.16), 0.64)
        : destructive ? mix(Theme.glossyButtonTop, Theme.destructive, 0.50)
        : mix(Theme.glossyButtonTop, Theme.warning, 0.40)
    readonly property color glossyHoverBottomBase: prominent ? mix(Theme.glossyButtonBottom, tint, 0.48)
        : destructive ? mix(Theme.glossyButtonBottom, Theme.destructive, 0.48)
        : mix(Theme.glossyButtonBottom, Theme.warning, 0.24)
    readonly property color glossyTop: Qt.lighter(glossyTopBase, 1.18)
    readonly property color glossyBottom: Qt.lighter(glossyBottomBase, 1.18)
    readonly property color glossyHoverTop: Qt.lighter(glossyHoverTopBase, 1.18)
    readonly property color glossyHoverBottom: Qt.lighter(glossyHoverBottomBase, 1.18)
    function glossyLift(fill) {
        const base = Theme.luminance(fill)
        const target = Math.min(1, base * 1.12)
        let lo = 0
        let hi = 1
        for (let i = 0; i < 10; ++i) {
            const t = (lo + hi) / 2
            if (Theme.luminance(mix(fill, Qt.rgba(1, 1, 1, fill.a), t)) < target) lo = t
            else hi = t
        }
        return mix(fill, Qt.rgba(1, 1, 1, fill.a), (lo + hi) / 2)
    }
    readonly property color glossyBubble: control.glossyLit
        ? glossyLift(control.glossyHoverTop)
        : Qt.darker(control.glossyTop, 2.6)
    readonly property color glossyEdge: Qt.darker(control.glossyLit ? control.glossyHoverTopBase : control.glossyTopBase, 2.35)

    contentItem: Item {
        implicitWidth: contents.implicitWidth
        implicitHeight: contents.implicitHeight

        RowLayout {
            id: contents
            anchors.centerIn: parent
            width: Math.min(parent.width, implicitWidth)
            spacing: 8
            PixelIcon {
                name: control.iconName
                size: control.large ? 24 : 20
                visible: name !== ""
            }
            Text {
                visible: control.iconText !== ""
                text: control.iconText
                font: control.font
                color: label.color
            }
            Item {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                implicitWidth: label.implicitWidth
                implicitHeight: label.implicitHeight
                Text {
                    visible: control.glossyLit
                    x: 1.5
                    y: 1.5
                    width: label.width
                    height: label.height
                    text: label.text
                    font: label.font
                    color: "#000000"
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignVCenter
                }
                Text {
                    id: label
                    anchors.fill: parent
                    text: control.text
                    font: control.font
                    color: Theme.glossy ? Theme.text
                         : control.destructive && !control.prominent ? Theme.destructiveLabel
                         : control.prominent ? (control.darkText ? Theme.accentTextDark : Theme.accentTextLight) : Theme.text
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
    }
    background: Item {
        HudPlate {
            anchors.fill: parent
            visible: !Theme.glossy
            cut: control.cornerCut
            fill: control.prominent ? control.actionFill
                  : control.down ? Theme.surfacePressed
                  : control.hovered ? (control.raised ? Theme.surfaceRaisedHover : Theme.surfaceHover)
                  : control.onInk ? Theme.night : Theme.panelRaised
            edge: control.activeFocus ? Theme.lime : control.prominent ? Qt.lighter(control.tint, control.edgeLighten) : Theme.rim
        }

        Rectangle {
            id: glossyBase
            anchors.fill: parent
            visible: Theme.glossy
            radius: Math.min(height / 2, control.large ? 18 : 12)
            gradient: Gradient {
                GradientStop { position: 0; color: control.glossyTop }
                GradientStop { position: 1; color: control.glossyBottom }
            }
            antialiasing: true
        }
        Rectangle {
            anchors.fill: parent
            visible: Theme.glossy
            radius: glossyBase.radius
            opacity: control.glossyLit ? 1 : 0
            gradient: Gradient {
                GradientStop { position: 0; color: control.glossyHoverTop }
                GradientStop { position: 1; color: control.glossyHoverBottom }
            }
            antialiasing: true
            Behavior on opacity { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
        }
        GlossyButtonBg {
            anchors.fill: parent
            visible: Theme.glossy
            active: control.glossyLit
            radius: glossyBase.radius
            color: control.glossyBubble
            opacity: control.glossyLit ? 1 : 0
            animate: control.glossyLit
            colorTransition: false
            Behavior on opacity { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
        }
        Rectangle {
            anchors.fill: parent
            visible: Theme.glossy
            radius: glossyBase.radius
            gradient: Gradient {
                GradientStop { position: 0.58; color: "transparent" }
                GradientStop { position: 1; color: Qt.rgba(0, 0, 0, 0.20) }
            }
            antialiasing: true
        }
        Rectangle {
            anchors.fill: parent
            visible: Theme.glossy
            radius: glossyBase.radius
            color: "transparent"
            border.width: 2
            border.color: control.glossyEdge
            antialiasing: true
            Behavior on border.color { ColorAnimation { duration: 150; easing.type: Easing.OutCubic } }
        }
    }
    opacity: enabled ? 1 : 0.45
}
