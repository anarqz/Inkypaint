// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick

// A cut-corner plate. The image is rendered once per look by InkPlateProvider
// (inkpaint.cpp) and nine-sliced, so resizing a plate never repaints it.
Item {
    id: plate
    property color fill: Theme.panel
    property color edge: Theme.rim
    property real cut: 12
    readonly property int shownCut: Math.max(0, Math.round(Math.min(cut, (width - 1) / 2, (height - 1) / 2)))
    BorderImage {
        anchors.fill: parent
        visible: plate.width > 1 && plate.height > 1
        source: visible ? "image://inkplate/" + plate.fill.toString().slice(1) + "/" + plate.edge.toString().slice(1)
                          + "/" + plate.shownCut + "/" + Math.max(1, Screen.devicePixelRatio).toFixed(2) : ""
        border { left: plate.shownCut + 2; top: plate.shownCut + 2; right: plate.shownCut + 2; bottom: plate.shownCut + 2 }
        smooth: true
    }
}
