// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
pragma Singleton
import QtQuick

// Three skins: Ink, Glass, Glossy
QtObject {
    readonly property bool glass: app.skin === "glass"
    readonly property bool glossy: app.skin === "glossy"
    readonly property bool ink: !glass && !glossy
    readonly property bool roundIcons: glass || glossy

    // Ink skin paints through the custom colours; glass and glossy have fixed palettes
    readonly property color primaryInk: glass ? "#0a84ff" : glossy ? "#c084fc" : app.appearanceColors.primaryInk
    readonly property color secondaryInk: glass ? "#3f4459" : glossy ? "#ff8a3d" : app.appearanceColors.secondaryInk
    readonly property color highlight: glass ? "#0a84ff" : glossy ? "#ff8a1f" : app.appearanceColors.highlight
    readonly property color backdrop: glass ? "#090a0d" : glossy ? "#0e0e0e" : app.appearanceColors.background

    // Glass stays nearly monochrome
    readonly property color lime: glass ? "#0a84ff" : glossy ? "#b8ff3c" : Qt.rgba(0.80, 0.95, 0.20, 1)
    readonly property color purple: glass ? "#5e5ce6" : glossy ? "#b56cff" : Qt.rgba(0.36, 0.24, 0.96, 1)
    readonly property color magenta: glass ? "#0a84ff" : glossy ? "#ff5ca8" : Qt.rgba(0.93, 0.22, 0.78, 1)
    readonly property color orange: glass ? "#5e5ce6" : glossy ? "#ff8a3d" : "#ff963e"
    readonly property color warning: glass ? "#ff9f0a" : glossy ? "#ffd23f" : "#ff963e"
    readonly property color destructive: glass ? "#ff453a" : glossy ? "#ff4055" : purple
    readonly property color destructiveLabel: glass ? "#ff6961" : glossy ? "#ff8a94" : "#ff8a8a"
    readonly property var avatarColors: glass
        ? ["#0a84ff", "#5e5ce6", "#64d2ff", "#3b82f6", "#6366f1", "#0ea5e9"]
        : glossy
        ? ["#c084fc", "#ff5ca8", "#b8ff3c", "#5ad8ff", "#ff8a3d", "#ffd23f"]
        : [purple, magenta, "#20b2aa", "#ff9f43", "#5b4bd6", "#ff6fae"]

    // Sidebar page colours
    readonly property color panePlay: glossy ? "#c084fc" : primaryInk
    readonly property color paneOnline: glossy ? "#ff5ca8" : magenta
    readonly property color paneMods: glossy ? "#b8ff3c" : lime
    readonly property color paneControls: glossy ? "#5ad8ff" : purple
    readonly property color paneSettings: glossy ? "#ffd23f" : magenta
    readonly property color paneFiles: glossy ? "#ff8a3d" : orange

    readonly property color night: glass ? "#0f0f12" : glossy ? "#08080c" : "#110f18"
    readonly property color dusk: glass ? "#1c1c1f" : glossy ? "#18181f" : "#292039"
    readonly property color panel: glass ? Qt.rgba(0.13, 0.13, 0.15, 0.72) : glossy ? Qt.rgba(0.075, 0.075, 0.095, 0.94) : "#201c27"
    readonly property color panelRaised: glass ? Qt.rgba(0.17, 0.17, 0.20, 0.86) : glossy ? "#1e1e26" : "#2c2636"
    readonly property color card: glass ? Qt.rgba(0.14, 0.14, 0.16, 0.80) : glossy ? Qt.rgba(0.055, 0.055, 0.07, 0.94) : "#211b29"
    readonly property color cardMuted: glass ? Qt.rgba(0.11, 0.11, 0.13, 0.62) : glossy ? Qt.rgba(0.065, 0.065, 0.085, 0.88) : "#201a28"
    readonly property color hero: glass ? Qt.rgba(0.15, 0.15, 0.18, 0.82) : glossy ? Qt.rgba(0.05, 0.05, 0.065, 0.92) : "#251e2e"
    readonly property color heroEdge: glass ? Qt.rgba(1, 1, 1, 0.10) : glossy ? Qt.rgba(1, 1, 1, 0.26) : "#654354"
    readonly property color statRow: glass ? Qt.rgba(1, 1, 1, 0.05) : glossy ? Qt.rgba(1, 1, 1, 0.055) : "#15121d"
    readonly property color statRowEdge: glass ? Qt.rgba(1, 1, 1, 0.07) : glossy ? Qt.rgba(1, 1, 1, 0.18) : "#43364f"

    readonly property color rim: glass ? Qt.rgba(1, 1, 1, 0.12) : glossy ? Qt.rgba(1, 1, 1, 0.22) : "#483d54"
    readonly property color glassBorder: glass ? Qt.rgba(1, 1, 1, 0.09) : glossy ? Qt.rgba(1, 1, 1, 0.16) : Qt.rgba(1, 1, 1, 0.13)
    readonly property color sidebar: glass ? Qt.rgba(0.07, 0.07, 0.09, 0.64) : glossy ? "#050507" : "#16131c"

    readonly property color text: glass ? "#f5f5f7" : glossy ? "#ffffff" : "#f4f1ff"
    readonly property color textMuted: glass ? "#a1a1a6" : glossy ? "#d4d4dc" : "#d9d1df"
    readonly property color secondary: glass ? Qt.rgba(0.96, 0.96, 0.98, 0.62) : glossy ? Qt.rgba(1, 1, 1, 0.66) : Qt.rgba(0.96, 0.95, 1, 0.62)
    readonly property color tertiary: glass ? Qt.rgba(0.96, 0.96, 0.98, 0.38) : glossy ? Qt.rgba(1, 1, 1, 0.40) : Qt.rgba(0.96, 0.95, 1, 0.4)

    readonly property color surfaceHover: glass ? Qt.rgba(1, 1, 1, 0.08) : glossy ? Qt.rgba(1, 1, 1, 0.10) : "#3a3045"
    readonly property color surfacePressed: glass ? Qt.rgba(1, 1, 1, 0.13) : glossy ? Qt.rgba(1, 1, 1, 0.16) : "#493a55"
    readonly property color surfaceRaisedHover: glass ? Qt.rgba(1, 1, 1, 0.10) : glossy ? Qt.rgba(1, 1, 1, 0.14) : "#51405d"
    readonly property color navSelected: glass ? Qt.rgba(1, 1, 1, 0.14) : glossy ? "transparent" : "#522743"
    readonly property color navSelectedEdge: glass ? "transparent" : glossy ? "transparent" : "#b83c84"
    readonly property color choiceSelected: glass ? Qt.rgba(1, 1, 1, 0.12) : glossy ? "#2b2b38" : "#522743"

    readonly property color accentTextDark: "#000000"
    readonly property color accentTextLight: "#ffffff"

    readonly property color glossyButtonBase: "#17171d"
    readonly property color glossyButtonTop: "#353541"
    readonly property color glossyButtonBottom: "#262630"
    readonly property color glossyPillFill: "#000000"
    readonly property color glossyPillFillHover: "#17171d"
    readonly property color glossyPillFillSelected: "#20202A"
    readonly property color glossyPillBubble: "#101014"
    readonly property color glossyPillBubbleHover: "#1f1f27"
    readonly property color glossyPillBubbleLit: "#30303F"

    readonly property color track: glass ? Qt.rgba(1, 1, 1, 0.18) : glossy ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(1, 1, 1, 0.16)
    readonly property color switchKnob: glass ? "#ffffff" : glossy ? "#f5f5f7" : "#ddd"
    readonly property color switchKnobOn: glass ? "#ffffff" : glossy ? "#101014" : "#16112b"

    readonly property color inset: glass ? "#161619" : glossy ? "#0d0d12" : "#14111e"
    readonly property color insetDeep: glass ? "#0e0e11" : glossy ? "#08080b" : "#0d0b14"
    readonly property color insetBorder: glass ? "#33333a" : glossy ? "#2c2c36" : "#322a40"
    readonly property color keyFace: glass ? "#2c2c2e" : glossy ? "#22222b" : "#1b1727"
    readonly property color keyHover: glass ? "#3a3a3c" : glossy ? "#30303b" : "#2c253c"
    readonly property color keyDisabled: glass ? "#1c1c1e" : glossy ? "#18181e" : "#14111d"
    readonly property color keyEdge: glass ? "#48484a" : glossy ? "#40404e" : "#342c44"
    readonly property color zone: glass ? "#2c2c2e" : glossy ? "#25252e" : "#1d182a"
    readonly property color zoneHover: glass ? "#3a3a3c" : glossy ? "#33333f" : "#302840"
    readonly property color zoneEdge: glass ? "#48484a" : glossy ? "#4a4a5a" : "#3e3552"
    readonly property color device: glass ? "#232326" : glossy ? "#1a1a21" : "#171323"
    readonly property color deviceEdge: glass ? "#48484a" : glossy ? "#424250" : "#433858"
    readonly property color deviceWell: glass ? "#18181b" : glossy ? "#0b0b10" : "#0f0c17"
    readonly property color deviceWellEdge: glass ? "#3a3a3c" : glossy ? "#343440" : "#3b324e"

    readonly property color backdropTop: glass ? "#0e0f12" : glossy ? "#0e0e0e" : backdrop
    readonly property color backdropBottom: glass ? "#07080a" : glossy ? "#0e0e0e" : Qt.tint(backdrop, "#243e2456")

    readonly property string family: Qt.platform.os === "windows" ? "Segoe UI" : "sans-serif"
    readonly property bool hasDisplayFont: paintballFamily !== ""
    readonly property string displayFamily: hasDisplayFont ? paintballFamily : family
    readonly property string titleFamily: glass ? family : displayFamily
    readonly property string mono: Qt.platform.os === "windows" ? "Cascadia Mono" : "monospace"

    function luminance(color) {
        function linear(channel) {
            return channel <= 0.04045 ? channel / 12.92 : Math.pow((channel + 0.055) / 1.055, 2.4)
        }
        return 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b)
    }
}
