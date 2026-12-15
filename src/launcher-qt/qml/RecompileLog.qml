// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

Flickable {
    id: view
    required property list<string> lines
    readonly property alias text: editor.text
    readonly property alias selectedText: editor.selectedText
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar {}
    SmoothWheel { viewport: view }

    function updateLog() {
        if (!visible || editor.selectedText.length) return
        const y = contentY
        const atEnd = contentHeight <= height || y + height >= contentHeight - 2
        const current = lines.join("\n")
        if (editor.text === current) return
        editor.text = current
        contentY = Math.max(0, Math.min(atEnd ? contentHeight : y, contentHeight - height))
    }

    onLinesChanged: {
        if (!lines.length) editor.deselect()
        updateLog()
    }
    onVisibleChanged: if (visible) updateLog(); else editor.deselect()
    Component.onCompleted: updateLog()

    TextArea.flickable: TextArea {
        id: editor
        objectName: "recompileLogText"
        Accessible.name: qsTr("Recompile log")
        readOnly: true
        selectByMouse: true
        persistentSelection: true
        textFormat: TextEdit.PlainText
        color: Theme.secondary
        selectionColor: Theme.purple
        selectedTextColor: Theme.text
        font.family: Theme.mono
        font.pixelSize: 12
        wrapMode: TextEdit.WrapAnywhere
        rightPadding: 12
        background: null
        onSelectedTextChanged: if (!selectedText.length) Qt.callLater(view.updateLog)
    }
}
