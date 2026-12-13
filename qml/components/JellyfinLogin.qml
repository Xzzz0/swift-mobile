pragma ComponentBehavior: Bound
import QtQuick
import Swift

// signing in to a jellyfin server: its address, then a name and password,
// or a quick connect code approved on a device already signed in. used by
// the settings and by the first setup.
Column {
    id: root

    readonly property bool waitingForCode: Jellyfin.quickConnectCode.length > 0
    /// the field the keyboard should leave in view
    readonly property Item firstField: server

    spacing: 10

    function signIn() {
        Jellyfin.signIn(server.text, user.text, password.text)
    }

    Component.onCompleted: {
        if (server.text.length > 0) {
            Jellyfin.checkQuickConnect(server.text)
        }
    }
    Connections {
        target: Jellyfin
        // never kept, here either
        function onConnectedChanged() {
            if (Jellyfin.connected) {
                password.text = ""
            }
        }
    }

    OutlinedTextField {
        id: server
        width: parent.width
        visible: !root.waitingForCode
        placeholder: qsTr("Server address, like http://192.168.1.10:8096")
        text: Jellyfin.server
        inputItem.inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
        onTextEdited: Jellyfin.checkQuickConnect(text)
        onAccepted: user.inputItem.forceActiveFocus()
    }
    OutlinedTextField {
        id: user
        width: parent.width
        visible: !root.waitingForCode
        placeholder: qsTr("Username")
        text: Jellyfin.userName
        inputItem.inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
        onAccepted: password.forceActiveFocus()
    }
    // the outlined field is a text edit, which cannot hide what is typed
    Rectangle {
        width: parent.width
        height: 48
        visible: !root.waitingForCode
        radius: Appearance.rounding.verySmall
        color: "transparent"
        border.width: password.activeFocus ? 2 : 1
        border.color: password.activeFocus ? Appearance.colors.primary : Appearance.colors.outline

        TextInput {
            id: password
            objectName: "jellyfinPassword"
            anchors.fill: parent
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            verticalAlignment: TextInput.AlignVCenter
            clip: true
            selectByMouse: true
            activeFocusOnTab: true
            echoMode: TextInput.Password
            inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
            color: Appearance.colors.onSurface
            selectionColor: Appearance.colors.primary
            selectedTextColor: Appearance.colors.onPrimary
            font.family: Appearance.fontFamily
            font.pixelSize: Appearance.fontSize.small
            onAccepted: root.signIn()

            StyledText {
                anchors.verticalCenter: parent.verticalCenter
                visible: password.text.length === 0
                text: qsTr("Password")
                color: Appearance.colors.onSurfaceVariant
                font.pixelSize: Appearance.fontSize.small
            }
        }
        HoverHandler {
            cursorShape: Qt.IBeamCursor
        }
    }

    Column {
        width: parent.width
        visible: root.waitingForCode
        spacing: 6

        StyledText {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            text: Jellyfin.quickConnectCode
            font.family: Appearance.monoFontFamily
            font.pixelSize: Appearance.fontSize.display
            font.weight: Font.Bold
            font.letterSpacing: 6
            color: Appearance.colors.primary
        }
        StyledText {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            text: qsTr("Enter this code under Quick Connect in Jellyfin, on a device where you are signed in.")
            color: Appearance.colors.onSurfaceVariant
            font.pixelSize: Appearance.fontSize.smallie
        }
    }

    StyledText {
        objectName: "jellyfinError"
        width: parent.width
        visible: Jellyfin.error.length > 0
        wrapMode: Text.Wrap
        text: qsTranslate("Jellyfin", Jellyfin.error)
        color: Appearance.colors.error
        font.pixelSize: Appearance.fontSize.smallie
    }

    Flow {
        width: parent.width
        spacing: 8

        TextButton {
            objectName: "jellyfinConnect"
            visible: !root.waitingForCode
            symbol: "login"
            text: qsTr("Connect")
            busy: Jellyfin.busy
            enabled: !Jellyfin.busy && server.text.trim().length > 0 && user.text.trim().length > 0
            onClicked: root.signIn()
        }
        TextButton {
            objectName: "jellyfinQuickConnect"
            visible: !root.waitingForCode && Jellyfin.quickConnectAvailable
            variant: TextButton.Tonal
            symbol: "key"
            text: qsTr("Quick Connect")
            enabled: !Jellyfin.busy
            onClicked: Jellyfin.beginQuickConnect(server.text)
        }
        TextButton {
            visible: root.waitingForCode
            variant: TextButton.Text
            text: qsTr("Cancel")
            onClicked: Jellyfin.cancelQuickConnect()
        }
    }
}
