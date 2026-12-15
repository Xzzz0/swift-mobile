pragma ComponentBehavior: Bound
import QtQuick
import Swift

// the tv stream mode (TvCast): the samsung televisions on the wi-fi, one tap
// to play there in swift's own player, and how it is going. the phone stays
// the remote; the television's remote works too.
Item {
    id: root

    property MaterialScheme scheme: PlayerStyle.darkScheme
    readonly property color secondaryText: Qt.rgba(1, 1, 1, 0.6)
    readonly property bool busy: TvCast.state === TvCast.Connecting || TvCast.state === TvCast.AskingTelevision
                                 || (TvCast.state === TvCast.Opening && TvCast.problem === TvCast.NoProblem)

    readonly property string headline: {
        switch (TvCast.state) {
        case TvCast.Connecting: return qsTr("Connecting to %1…").arg(TvCast.televisionName)
        case TvCast.AskingTelevision: return qsTr("Allow Swift on your TV")
        case TvCast.Opening: return TvCast.problem === TvCast.NotOpened ? qsTr("Open Swift on your TV")
                                                                         : qsTr("Opening Swift on %1…").arg(TvCast.televisionName)
        case TvCast.Streaming: return qsTr("Playing on %1").arg(TvCast.televisionName)
        default: return qsTr("Play on a TV")
        }
    }
    readonly property string detail: {
        if (TvCast.state === TvCast.AskingTelevision) {
            return qsTr("Your TV asks whether to let Swift in. Choose Allow with its remote.")
        }
        if (TvCast.state === TvCast.Opening && TvCast.problem === TvCast.NotOpened) {
            return qsTr("Open the TV's browser and go to this address:")
        }
        if (TvCast.state === TvCast.Streaming) {
            return qsTr("The sound comes from the TV now. If it stays quiet, press OK on the TV's remote once.")
        }
        switch (TvCast.problem) {
        case TvCast.Unreachable: return qsTr("No TV answered there. Is it on the same Wi-Fi?")
        case TvCast.Refused: return qsTr("The TV did not let Swift in. Allow it under Settings → General → External Device Manager → Device Connection Manager.")
        case TvCast.NoNetwork: return qsTr("Swift could not open its page on this network.")
        case TvCast.Untrusted: return qsTr("This TV identifies itself differently than last time, so Swift did not connect. If the TV was reset, trust it again.")
        default: return qsTr("Samsung TVs with Tizen show Swift's player in their browser. The phone and the TV need the same Wi-Fi.")
        }
    }

    implicitHeight: column.implicitHeight + 44

    Component.onCompleted: {
        if (TvCast.state === TvCast.Off && TvCast.televisions.length === 0) {
            TvCast.search()
        }
    }

    Flickable {
        anchors.fill: parent
        contentHeight: column.implicitHeight + 64
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        Column {
            id: column
            y: 32
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(parent.width - 32, 380)
            spacing: 16

            ShapeIcon {
                anchors.horizontalCenter: parent.horizontalCenter
                symbol: TvCast.state === TvCast.Streaming ? "connected_tv" : "tv"
                size: 72
                iconSize: 34
                color: TvCast.state === TvCast.Streaming ? root.scheme.primary : Qt.rgba(1, 1, 1, 0.14)
                iconColor: TvCast.state === TvCast.Streaming ? root.scheme.onPrimary : "white"
            }

            StyledText {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: root.headline
                wrapMode: Text.Wrap
                font.pixelSize: Appearance.fontSize.larger
                font.weight: Font.Bold
                color: "white"
                animateChange: true
                changeDistanceY: 0
            }
            StyledText {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: root.detail
                wrapMode: Text.Wrap
                color: root.secondaryText
            }
            StyledText {
                objectName: "tvPageUrl"
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: TvCast.state === TvCast.Opening && TvCast.problem === TvCast.NotOpened
                text: TvCast.pageUrl
                wrapMode: Text.WrapAnywhere
                font.pixelSize: Appearance.fontSize.larger
                font.weight: Font.Bold
                color: root.scheme.primary
            }
            LoadingSpinner {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: root.busy
            }

            // the televisions found, while none is chosen
            Column {
                width: parent.width
                spacing: 8
                visible: TvCast.state === TvCast.Off

                Repeater {
                    model: TvCast.televisions
                    delegate: TextButton {
                        required property var modelData
                        width: parent.width
                        scheme: root.scheme
                        symbol: "tv"
                        text: modelData.name
                        colBackground: Qt.rgba(1, 1, 1, 0.14)
                        colBackgroundHover: Qt.rgba(1, 1, 1, 0.2)
                        colRipple: Qt.rgba(1, 1, 1, 0.24)
                        labelColor: "white"
                        onClicked: TvCast.start(modelData.address)
                    }
                }
                // one place for both, so the field below does not jump
                Item {
                    width: parent.width
                    height: again.height

                    StyledText {
                        anchors.centerIn: parent
                        visible: TvCast.searching
                        text: qsTr("Looking for TVs…")
                        color: root.secondaryText
                    }
                    TextButton {
                        id: again
                        anchors.horizontalCenter: parent.horizontalCenter
                        scheme: root.scheme
                        symbol: "refresh"
                        text: qsTr("Search Again")
                        variant: TextButton.Text
                        labelColor: "white"
                        visible: !TvCast.searching
                        onClicked: TvCast.search()
                    }
                }

                // a television asleep does not answer the search; its address does
                Row {
                    width: parent.width
                    spacing: 8

                    OutlinedTextField {
                        id: address
                        objectName: "tvAddress"
                        width: parent.width - go.width - 8
                        placeholder: qsTr("TV's IP address")
                        text: Settings.value("tvLastAddress", "")
                        onAccepted: go.clicked()
                    }
                    TextButton {
                        id: go
                        anchors.verticalCenter: address.verticalCenter
                        scheme: root.scheme
                        text: qsTr("Connect")
                        enabled: address.text.trim().length > 0
                        onClicked: {
                            Settings.setValue("tvLastAddress", address.text.trim())
                            TvCast.start(address.text.trim())
                        }
                    }
                }
            }

            TextButton {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: TvCast.state === TvCast.Off && TvCast.problem === TvCast.Untrusted
                scheme: root.scheme
                symbol: "verified_user"
                text: qsTr("Trust This TV Again")
                onClicked: TvCast.trustAgain()
            }
            TextButton {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: TvCast.state !== TvCast.Off
                scheme: root.scheme
                symbol: "close"
                text: TvCast.state === TvCast.Streaming ? qsTr("Play on This Phone") : qsTr("Cancel")
                colBackground: Qt.rgba(1, 1, 1, 0.14)
                colBackgroundHover: Qt.rgba(1, 1, 1, 0.2)
                colRipple: Qt.rgba(1, 1, 1, 0.24)
                labelColor: "white"
                onClicked: TvCast.stop()
            }
        }
    }
}
