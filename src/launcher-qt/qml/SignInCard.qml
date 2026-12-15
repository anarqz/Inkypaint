// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Signing in to LinkSol: on the Online page, and in the question setting up asks before it starts
HudCard {
    id: card
    readonly property var online: app.online
    property bool switching: false
    signal cancelled()
    tint: Theme.magenta
    heading: switching ? qsTr("Switch LinkSol account") : qsTr("Sign in to LinkSol")
    ColumnLayout {
        width: parent.width
        spacing: 14
        InkField {
            id: userField
            Layout.fillWidth: true
            Accessible.name: qsTr("Username")
            placeholderText: qsTr("User name")
            enabled: online.account !== "signingIn"
            onAccepted: passwordField.forceActiveFocus()
        }
        InkField {
            id: passwordField
            Layout.fillWidth: true
            Accessible.name: qsTr("Password")
            placeholderText: qsTr("Password")
            echoMode: TextInput.Password
            enabled: online.account !== "signingIn"
            onAccepted: card.signIn()
        }
        InkButton {
            text: qsTr("Server settings")
            iconText: serverField.visible ? "▾" : "▸"
            onClicked: {
                serverField.visible = !serverField.visible
                if (serverField.visible) serverField.forceActiveFocus()
            }
        }
        InkField {
            id: serverField
            visible: false
            mono: true
            Layout.fillWidth: true
            placeholderText: online.defaultServer
            enabled: online.account !== "signingIn"
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 16
            InkText {
                text: Qt.platform.os === "windows"
                    ? qsTr("Your password stays on this PC, protected for your Windows account.")
                    : qsTr("Your password stays on this PC, readable only by your user.")
                kind: "caption"
                Layout.fillWidth: true
            }
            InkButton {
                visible: card.switching
                text: qsTr("Cancel")
                enabled: online.account !== "signingIn"
                onClicked: card.cancelled()
            }
            InkButton {
                prominent: true
                text: online.account === "signingIn" ? qsTr("Signing In…") : qsTr("Sign In")
                enabled: userField.text !== "" && passwordField.text !== "" && online.account !== "signingIn"
                onClicked: card.signIn()
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.rim }
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            InkText {
                text: qsTr("Use /register in the LinkSol Discord to create an account.")
                kind: "caption"
                Layout.fillWidth: true
            }
            InkButton { text: qsTr("Register on Discord"); onClicked: Qt.openUrlExternally("https://discord.doughston.dev") }
        }
    }
    function signIn() {
        if (userField.text === "" || passwordField.text === "") return
        online.signIn(userField.text, passwordField.text, serverField.text)
    }
    function resetFields() {
        userField.text = switching ? "" : online.username
        serverField.text = online.server === online.defaultServer ? "" : online.server
        passwordField.clear()
    }
    Component.onCompleted: resetFields()
    onVisibleChanged: if (visible) resetFields(); else passwordField.clear()
}
