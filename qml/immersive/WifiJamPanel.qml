pragma ComponentBehavior: Bound
import QtQuick
import Swift

// a jam of swift's own on the wi-fi (WifiJam), for spotify and jellyfin
// together. without one: the jams nearby, found by themselves, and starting
// one, where everyone hears it or only this phone plays. in one: what plays,
// whether this phone has it, the jam's transport, what comes next, who is in
// it and, for the host, what the others may do. songs go in from a song's
// menu ("Add to Jam").
Item {
    id: root

    property MaterialScheme scheme: PlayerStyle.darkScheme
    readonly property color secondaryText: Qt.rgba(1, 1, 1, 0.6)
    /// there is a spotify jam to switch to instead
    property bool offersSpotifyJam: false
    signal spotifyJamRequested()

    implicitHeight: (WifiJam.active ? inJam.implicitHeight : noJam.implicitHeight) + 48

    component PanelButton: TextButton {
        scheme: root.scheme
        colBackground: Qt.rgba(1, 1, 1, 0.14)
        colBackgroundHover: Qt.rgba(1, 1, 1, 0.2)
        colRipple: Qt.rgba(1, 1, 1, 0.24)
        labelColor: "white"
    }
    component JamTransport: IconButton {
        scheme: root.scheme
        size: 44
        iconSize: 24
        iconColor: "white"
        colBackground: Qt.rgba(1, 1, 1, 0.08)
        colBackgroundHover: Qt.rgba(1, 1, 1, 0.14)
        colRipple: Qt.rgba(1, 1, 1, 0.24)
        enabled: WifiJam.canControl
    }
    component Caption: StyledText {
        font.pixelSize: Appearance.fontSize.smaller
        font.weight: Font.Medium
        color: root.secondaryText
    }

    Component.onCompleted: if (WifiJam.state === WifiJam.Off) WifiJam.search()
    // jams start and end while one looks
    Timer {
        interval: 8000
        repeat: true
        running: root.visible && WifiJam.state === WifiJam.Off
        onTriggered: WifiJam.search()
    }

    // --- no jam: the ones nearby, or a new one ----------------------------------

    Flickable {
        anchors.fill: parent
        visible: !WifiJam.active
        contentHeight: noJam.implicitHeight + 48
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        Column {
            id: noJam
            objectName: "wifiJamStart"
            y: 24
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(parent.width - 32, 380)
            spacing: 14

            ShapeIcon {
                anchors.horizontalCenter: parent.horizontalCenter
                symbol: "groups"
                size: 72
                iconSize: 34
                color: Qt.rgba(1, 1, 1, 0.14)
                iconColor: "white"
            }
            StyledText {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: WifiJam.state === WifiJam.Joining ? qsTr("Joining…") : qsTr("Jam in this Wi-Fi")
                font.pixelSize: Appearance.fontSize.larger
                font.weight: Font.Bold
                color: "white"
            }
            StyledText {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: root.secondaryText
                text: {
                    switch (WifiJam.problem) {
                    case WifiJam.Unreachable: return qsTr("That jam did not answer. Is it still on, in this Wi-Fi?")
                    case WifiJam.Ended: return qsTr("The jam has ended.")
                    case WifiJam.NoNetwork: return qsTr("Swift could not start a jam on this network.")
                    default: return qsTr("Listen together with the people around you, whether they use Spotify or Jellyfin. Everyone needs the same Wi-Fi.")
                    }
                }
            }
            LoadingSpinner {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: WifiJam.state === WifiJam.Joining
            }

            Caption {
                visible: WifiJam.state === WifiJam.Off
                topPadding: 6
                text: qsTr("Nearby")
            }
            Repeater {
                model: WifiJam.state === WifiJam.Off ? WifiJam.found : []
                delegate: PanelButton {
                    required property var modelData
                    width: noJam.width
                    symbol: "groups"
                    text: qsTr("%1 · %n listening", "", modelData.members).arg(modelData.name)
                    onClicked: WifiJam.join(modelData.address)
                }
            }
            // one place for both, so nothing below jumps
            Item {
                width: parent.width
                height: again.height
                visible: WifiJam.state === WifiJam.Off

                StyledText {
                    anchors.centerIn: parent
                    visible: WifiJam.searching && WifiJam.found.length === 0
                    text: qsTr("Looking for jams…")
                    color: root.secondaryText
                }
                TextButton {
                    id: again
                    anchors.horizontalCenter: parent.horizontalCenter
                    scheme: root.scheme
                    symbol: "refresh"
                    text: WifiJam.found.length === 0 ? qsTr("No jam nearby. Search Again") : qsTr("Search Again")
                    variant: TextButton.Text
                    labelColor: "white"
                    visible: !WifiJam.searching
                    onClicked: WifiJam.search()
                }
            }

            Caption {
                visible: WifiJam.state === WifiJam.Off
                topPadding: 6
                text: qsTr("Start one")
            }
            PanelButton {
                objectName: "wifiJamEveryone"
                width: parent.width
                visible: WifiJam.state === WifiJam.Off
                variant: TextButton.Filled
                colBackground: "white"
                colBackgroundHover: Qt.rgba(1, 1, 1, 0.88)
                labelColor: "#141414"
                symbol: "headphones"
                text: qsTr("Everyone Hears It")
                onClicked: WifiJam.host(true)
            }
            StyledText {
                width: parent.width
                visible: WifiJam.state === WifiJam.Off
                wrapMode: Text.Wrap
                font.pixelSize: Appearance.fontSize.smaller
                color: root.secondaryText
                text: qsTr("Each phone plays along from its own music. Who doesn't have a song hears the next one.")
            }
            PanelButton {
                objectName: "wifiJamHostOnly"
                width: parent.width
                visible: WifiJam.state === WifiJam.Off
                symbol: "speaker"
                text: qsTr("Only This Phone Plays")
                onClicked: WifiJam.host(false)
            }
            StyledText {
                width: parent.width
                visible: WifiJam.state === WifiJam.Off
                wrapMode: Text.Wrap
                font.pixelSize: Appearance.fontSize.smaller
                color: root.secondaryText
                text: qsTr("For a party: the music comes from here, for example through a speaker or the TV. The others add songs and steer.")
            }

            PanelButton {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: WifiJam.state === WifiJam.Joining
                symbol: "close"
                text: qsTr("Cancel")
                onClicked: WifiJam.leave()
            }
            TextButton {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: root.offersSpotifyJam && WifiJam.state === WifiJam.Off
                scheme: root.scheme
                variant: TextButton.Text
                labelColor: "white"
                symbol: "link"
                text: qsTr("Spotify Jam Instead")
                onClicked: root.spotifyJamRequested()
            }
        }
    }

    // --- in a jam -----------------------------------------------------------------

    Flickable {
        anchors.fill: parent
        visible: WifiJam.active
        contentHeight: inJam.implicitHeight + 48
        boundsBehavior: Flickable.DragAndOvershootBounds
        clip: true

        Column {
            id: inJam
            objectName: "wifiJamActive"
            y: 24
            x: 16
            width: parent.width - 32
            spacing: 18

            Row {
                spacing: 12

                ShapeIcon {
                    symbol: "groups"
                    size: 48
                    iconSize: 26
                    color: Qt.rgba(1, 1, 1, 0.12)
                    iconColor: "white"
                }
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2

                    StyledText {
                        text: WifiJam.jamName
                        font.pixelSize: Appearance.fontSize.larger
                        font.weight: Font.Bold
                        color: "white"
                    }
                    StyledText {
                        text: WifiJam.everyoneHears ? qsTr("Everyone hears it on their own phone")
                                                    : WifiJam.isHost ? qsTr("Plays on this phone")
                                                                     : qsTr("Plays on the host's phone")
                        color: root.secondaryText
                    }
                }
            }

            // what plays, and whether this phone has it
            Rectangle {
                width: parent.width
                height: missingText.implicitHeight + 24
                radius: 16
                visible: WifiJam.missing && (WifiJam.everyoneHears || WifiJam.isHost)
                color: Qt.rgba(1, 1, 1, 0.1)

                StyledText {
                    id: missingText
                    anchors.fill: parent
                    anchors.margins: 12
                    wrapMode: Text.Wrap
                    color: "white"
                    text: qsTr("This song isn't in your music, so you'll hear the next one. The others keep listening.")
                }
            }
            Row {
                width: parent.width
                spacing: 12
                visible: WifiJam.queue.length > 0

                ArtworkImage {
                    width: 64
                    height: 64
                    squiggly: false
                    source: WifiJam.queue.length > 0 ? WifiJam.queue[0].artworkUrl : ""
                }
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width - 76
                    spacing: 2

                    StyledText {
                        width: parent.width
                        elide: Text.ElideRight
                        text: WifiJam.queue.length > 0 ? WifiJam.queue[0].name : ""
                        font.weight: Font.Bold
                        color: "white"
                    }
                    StyledText {
                        width: parent.width
                        elide: Text.ElideRight
                        text: WifiJam.queue.length > 0 ? WifiJam.queue[0].artists : ""
                        color: root.secondaryText
                    }
                }
            }
            StyledText {
                width: parent.width
                visible: WifiJam.queue.length === 0
                wrapMode: Text.Wrap
                color: root.secondaryText
                text: qsTr("Nothing in the jam yet. Add songs from a song's menu: Add to Jam.")
            }
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 16
                visible: WifiJam.queue.length > 0

                JamTransport {
                    symbol: "skip_previous"
                    onClicked: WifiJam.previous()
                }
                JamTransport {
                    objectName: "wifiJamToggle"
                    symbol: WifiJam.playing ? "pause" : "play_arrow"
                    onClicked: WifiJam.toggle()
                }
                JamTransport {
                    symbol: "skip_next"
                    onClicked: WifiJam.next()
                }
            }

            // what comes next
            Column {
                width: parent.width
                spacing: 8
                visible: WifiJam.queue.length > 1

                Caption {
                    text: qsTr("Up Next")
                }
                Repeater {
                    model: WifiJam.queue.slice(1, 31)
                    delegate: Row {
                        id: upNext
                        required property var modelData
                        width: parent.width
                        spacing: 12

                        ArtworkImage {
                            width: 40
                            height: 40
                            squiggly: false
                            source: upNext.modelData.artworkUrl
                        }
                        Column {
                            anchors.verticalCenter: parent.verticalCenter
                            width: parent.width - 52

                            StyledText {
                                width: parent.width
                                elide: Text.ElideRight
                                text: upNext.modelData.name
                                color: "white"
                            }
                            StyledText {
                                width: parent.width
                                elide: Text.ElideRight
                                text: upNext.modelData.by.length > 0
                                      ? qsTr("%1 · added by %2").arg(upNext.modelData.artists).arg(upNext.modelData.by)
                                      : upNext.modelData.artists
                                font.pixelSize: Appearance.fontSize.smaller
                                color: root.secondaryText
                            }
                        }
                    }
                }
            }

            // spotify's own app joins through a spotify jam on this phone
            Column {
                objectName: "wifiJamBridge"
                width: parent.width
                spacing: 8
                visible: WifiJam.canBridge || WifiJam.bridged

                Caption {
                    text: qsTr("Spotify App")
                }
                StyledText {
                    width: parent.width
                    visible: !WifiJam.bridged
                    wrapMode: Text.Wrap
                    color: root.secondaryText
                    text: qsTr("Friends without Swift can join from Spotify's own app. This jam then also plays as a Spotify jam on this phone. While a song that isn't on Spotify plays, the Spotify jam waits.")
                }
                PanelButton {
                    objectName: "wifiJamOpenBridge"
                    visible: !WifiJam.bridged
                    variant: TextButton.Tonal
                    symbol: "qr_code_2"
                    text: qsTr("Let Spotify App Join")
                    onClicked: WifiJam.openBridge()
                }
                QrCode {
                    objectName: "wifiJamQr"
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.min(parent.width, 240)
                    height: width
                    visible: WifiJam.bridgeLink.length > 0
                    text: WifiJam.bridgeLink
                }
                StyledText {
                    width: parent.width
                    visible: WifiJam.bridged
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                    color: root.secondaryText
                    text: WifiJam.bridgeError.length > 0 ? WifiJam.bridgeError
                        : WifiJam.bridgeLink.length > 0 ? qsTr("Scan it with a phone's camera, or send the link.")
                                                        : qsTr("Opening the Spotify jam…")
                }
                Flow {
                    width: parent.width
                    spacing: 8
                    visible: WifiJam.bridged

                    PanelButton {
                        variant: TextButton.Tonal
                        symbol: "share"
                        text: qsTr("Share Link")
                        enabled: WifiJam.bridgeLink.length > 0
                        onClicked: App.shareText(WifiJam.bridgeLink)
                    }
                    PanelButton {
                        variant: TextButton.Tonal
                        symbol: "close"
                        text: qsTr("Stop Spotify Jam")
                        onClicked: WifiJam.closeBridge()
                    }
                }
            }

            // who is in it, and what they may
            Column {
                width: parent.width
                spacing: 8

                Caption {
                    text: qsTr("Listening · %1").arg(WifiJam.members.length)
                }
                Repeater {
                    model: WifiJam.members
                    delegate: Item {
                        id: member
                        required property var modelData
                        readonly property bool jellyfin: modelData.service === "jellyfin"
                        readonly property bool spotifyApp: modelData.service === "spotify-app"
                        width: parent.width
                        height: 44

                        ShapeIcon {
                            id: avatar
                            anchors.verticalCenter: parent.verticalCenter
                            symbol: member.jellyfin ? "dns" : "music_note"
                            size: 36
                            iconSize: 18
                            color: Qt.rgba(1, 1, 1, 0.12)
                            iconColor: "white"
                        }
                        Column {
                            anchors.left: avatar.right
                            anchors.leftMargin: 12
                            anchors.right: rights.left
                            anchors.verticalCenter: parent.verticalCenter

                            StyledText {
                                width: parent.width
                                elide: Text.ElideRight
                                text: member.modelData.isMe ? qsTr("%1 (you)").arg(member.modelData.name) : member.modelData.name
                                color: "white"
                            }
                            StyledText {
                                width: parent.width
                                elide: Text.ElideRight
                                font.pixelSize: Appearance.fontSize.smaller
                                color: root.secondaryText
                                text: (member.modelData.isHost ? qsTr("Host") + " · " : "")
                                      + (member.jellyfin ? "Jellyfin" : member.spotifyApp ? qsTr("Spotify app") : "Spotify")
                            }
                        }
                        // the host's say over each guest: adding songs, steering
                        Row {
                            id: rights
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 4
                            // spotify's app has its own say
                            visible: WifiJam.isHost && !member.modelData.isHost && !member.spotifyApp

                            IconButton {
                                scheme: root.scheme
                                symbol: "playlist_add"
                                toggleable: true
                                toggled: member.modelData.canAdd
                                tooltip: qsTr("May add songs")
                                onClicked: WifiJam.setRights(member.modelData.id, !member.modelData.canAdd, member.modelData.canControl)
                            }
                            IconButton {
                                scheme: root.scheme
                                symbol: "play_pause"
                                toggleable: true
                                toggled: member.modelData.canControl
                                tooltip: qsTr("May pause and skip")
                                onClicked: WifiJam.setRights(member.modelData.id, member.modelData.canAdd, !member.modelData.canControl)
                            }
                        }
                    }
                }
            }

            // what a guest who comes in may do
            Column {
                width: parent.width
                spacing: 4
                visible: WifiJam.isHost

                Caption {
                    text: qsTr("New guests may")
                }
                Repeater {
                    model: [{ text: qsTr("Add songs"), add: true }, { text: qsTr("Pause and skip"), add: false }]
                    delegate: Item {
                        id: rule
                        required property var modelData
                        width: parent.width
                        height: 44

                        StyledText {
                            anchors.verticalCenter: parent.verticalCenter
                            text: rule.modelData.text
                            color: "white"
                        }
                        StyledSwitch {
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            scheme: root.scheme
                            checked: rule.modelData.add ? WifiJam.guestsAdd : WifiJam.guestsControl
                            onToggled: {
                                if (rule.modelData.add) {
                                    WifiJam.guestsAdd = checked
                                } else {
                                    WifiJam.guestsControl = checked
                                }
                            }
                        }
                    }
                }
            }

            StyledText {
                width: parent.width
                visible: !WifiJam.canAdd
                wrapMode: Text.Wrap
                color: root.secondaryText
                text: qsTr("The host decides what you may do in this jam.")
            }

            PanelButton {
                objectName: "wifiJamLeave"
                anchors.horizontalCenter: parent.horizontalCenter
                symbol: WifiJam.isHost ? "stop_circle" : "logout"
                text: WifiJam.isHost ? qsTr("End Jam") : qsTr("Leave Jam")
                onClicked: WifiJam.leave()
            }
        }
    }
}
