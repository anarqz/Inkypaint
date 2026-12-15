// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
pragma Singleton
import QtQuick

// Splatoon's inks, for accents on a quiet dark app (src/launcher's Ink)
QtObject {
    readonly property color primaryInk: app.appearanceColors.primaryInk
    readonly property color secondaryInk: app.appearanceColors.secondaryInk
    readonly property color highlight: app.appearanceColors.highlight
    readonly property color backdrop: app.appearanceColors.background
    readonly property color lime: Qt.rgba(0.80, 0.95, 0.20, 1)
    readonly property color purple: Qt.rgba(0.36, 0.24, 0.96, 1)
    readonly property color magenta: Qt.rgba(0.93, 0.22, 0.78, 1)
    readonly property color night: "#110f18"
    readonly property color dusk: "#292039"
    readonly property color panel: "#201c27"
    readonly property color panelRaised: "#2c2636"
    readonly property color rim: "#483d54"
    readonly property color orange: "#ff963e"
    readonly property color text: "#f4f1ff"
    readonly property color secondary: Qt.rgba(0.96, 0.95, 1, 0.62)
    readonly property color tertiary: Qt.rgba(0.96, 0.95, 1, 0.4)
    readonly property color glassBorder: Qt.rgba(1, 1, 1, 0.13)
    readonly property string family: Qt.platform.os === "windows" ? "Segoe UI" : "sans-serif"
    readonly property bool hasDisplayFont: paintballFamily !== ""
    readonly property string displayFamily: hasDisplayFont ? paintballFamily : family
    readonly property string mono: Qt.platform.os === "windows" ? "Cascadia Mono" : "monospace"

    function luminance(color) {
        function linear(channel) {
            return channel <= 0.04045 ? channel / 12.92 : Math.pow((channel + 0.055) / 1.055, 2.4)
        }
        return 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b)
    }
}
