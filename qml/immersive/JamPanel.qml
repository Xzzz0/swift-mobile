pragma ComponentBehavior: Bound
import QtQuick
import Swift

// the jam panel (Jam): listening together through spotify's jam. without one
// it starts one or joins one from a link; with one it shows who is in it and
// where it plays, the link to invite more, what the jam plays and what comes
// next, the jam's own transport, and ending or leaving it. songs go in from
// a song's menu ("Add to Jam").
Item {
    id: root

    property MaterialScheme scheme: PlayerStyle.darkScheme
    readonly property color secondaryText: Qt.rgba(1, 1, 1, 0.6)
    property bool copied: false
    signal wifiJamRequested()

    // asked after every few seconds while it is open
    Component.onCompleted: Jam.watching = true
    Component.onDestruction: Jam.watching = false

    function deviceSymbol(type: string): string {
        switch (type) {
        case "SMARTPHONE": return "smartphone"
        case "COMPUTER": return "computer"
        case "TABLET": return "tablet"
        case "TV": return "tv"
        case "SPEAKER": return "speaker"
        case "CAST_AUDIO":
        case "CAST_VIDEO": return "cast"
        default: return "devices"
        }
    }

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
        enabled: Jam.canControl && !Jam.busy
    }

    EmptyState {
        anchors.centerIn: parent
        width: parent.width - 32
        Reveal.shown: !Jam.available && !Jam.active
        scheme: root.scheme
        symbol: "groups"
        title: qsTr("Jam")
        description: qsTr("Log in to Spotify to listen together.")
    }

    LoadingSpinner {
        anchors.centerIn: parent
        Reveal.shown: Jam.available && !Jam.checked
        running: visible
        color: "white"
        trackColor: Qt.rgba(1, 1, 1, 0.16)
    }

    // --- no jam: start one, or join one -----------------------------------------

    Column {
        id: noJam
        objectName: "jamStart"
        anchors.centerIn: parent
        width: Math.min(parent.width - 32, 380)
        spacing: 16
        Reveal.shown: Jam.available && Jam.checked && !Jam.active

        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 96
            height: 96
            radius: 48
            color: Qt.rgba(1, 1, 1, 0.1)

            MaterialSymbol {
                anchors.centerIn: parent
                text: "groups"
                iconSize: 48
                fill: 1
                color: "white"
            }
        }
        StyledText {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("Start a Jam")
            font.pixelSize: Appearance.fontSize.larger
            font.weight: Font.Bold
            color: "white"
        }
        StyledText {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            text: qsTr("Listen together: everyone adds songs to one queue. The jam plays on the device Spotify is playing on, like your phone or a speaker.")
            color: root.secondaryText
        }
        PanelButton {
            objectName: "jamStartButton"
            anchors.horizontalCenter: parent.horizontalCenter
            variant: TextButton.Filled
            colBackground: "white"
            colBackgroundHover: Qt.rgba(1, 1, 1, 0.88)
            labelColor: "#141414"
            symbol: "group_add"
            text: qsTr("Start Jam")
            busy: Jam.busy
            enabled: !Jam.busy
            onClicked: Jam.start()
        }

        StyledText {
            width: parent.width
            topPadding: 8
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("or join one with its link")
            font.pixelSize: Appearance.fontSize.smaller
            color: root.secondaryText
        }
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 8

            Rectangle {
                width: Math.min(noJam.width - joinButton.width - 8, 260)
                height: 40
                radius: 20
                color: Qt.rgba(1, 1, 1, 0.08)
                border.width: link.activeFocus ? 2 : 1
                border.color: link.activeFocus ? Qt.rgba(1, 1, 1, 0.7) : Qt.rgba(1, 1, 1, 0.16)

                TextInput {
                    id: link
                    objectName: "jamLinkField"
                    anchors.fill: parent
                    leftPadding: 16
                    rightPadding: 16
                    verticalAlignment: TextInput.AlignVCenter
                    clip: true
                    color: "white"
                    selectionColor: Qt.rgba(1, 1, 1, 0.3)
                    selectByMouse: true
                    font.family: Appearance.fontFamily
                    font.pixelSize: Appearance.fontSize.small
                    onAccepted: if (text.length > 0) Jam.join(text)

                    StyledText {
                        anchors.left: parent.left
                        anchors.leftMargin: 16
                        anchors.verticalCenter: parent.verticalCenter
                        visible: link.text.length === 0
                        text: qsTr("Paste a jam link")
                        color: Qt.rgba(1, 1, 1, 0.4)
                    }
                }
            }
            PanelButton {
                id: joinButton
                variant: TextButton.Tonal
                symbol: "login"
                text: qsTr("Join")
                enabled: link.text.length > 0 && !Jam.busy
                onClicked: Jam.join(link.text)
            }
        }
        TextButton {
            anchors.horizontalCenter: parent.horizontalCenter
            scheme: root.scheme
            variant: TextButton.Text
            labelColor: "white"
            symbol: "wifi"
            text: qsTr("Jam in this Wi-Fi Instead")
            onClicked: root.wifiJamRequested()
        }
    }

    // --- in a jam ---------------------------------------------------------------

    Flickable {
        id: scroll
        objectName: "jamActive"
        anchors.fill: parent
        Reveal.shown: Jam.active
        contentHeight: jamColumn.implicitHeight + 48
        boundsBehavior: Flickable.DragAndOvershootBounds
        clip: true

        Column {
            id: jamColumn
            y: 24
            x: 16
            width: scroll.width - 32
            spacing: 18

            // where it plays
            Row {
                spacing: 12

                Rectangle {
                    width: 48
                    height: 48
                    radius: 24
                    color: Qt.rgba(1, 1, 1, 0.12)

                    MaterialSymbol {
                        anchors.centerIn: parent
                        text: "groups"
                        iconSize: 26
                        fill: 1
                        color: "white"
                    }
                }
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2

                    StyledText {
                        text: Jam.isOwner ? qsTr("Your Jam") : qsTr("Jam")
                        font.pixelSize: Appearance.fontSize.larger
                        font.weight: Font.Bold
                        color: "white"
                    }
                    Row {
                        spacing: 4
                        visible: Jam.hostDeviceName.length > 0

                        MaterialSymbol {
                            anchors.verticalCenter: parent.verticalCenter
                            text: root.deviceSymbol(Jam.hostDeviceType)
                            iconSize: 16
                            color: root.secondaryText
                        }
                        StyledText {
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Playing on %1").arg(Jam.hostDeviceName)
                            color: root.secondaryText
                        }
                    }
                }
            }

            // who is in it
            Column {
                width: parent.width
                spacing: 8

                StyledText {
                    text: Jam.maxMembers > 0 ? qsTr("Listening · %1 of %2").arg(Jam.members.count).arg(Jam.maxMembers)
                                             : qsTr("Listening")
                    font.pixelSize: Appearance.fontSize.smaller
                    font.weight: Font.Medium
                    color: root.secondaryText
                }
                Flow {
                    width: parent.width
                    spacing: 8

                    Repeater {
                        model: Jam.members

                        delegate: Rectangle {
                            id: member

                            required property string name
                            required property url imageUrl
                            required property bool isCurrentUser
                            required property bool isOwner

                            width: chip.implicitWidth + 12
                            height: 36
                            radius: 18
                            color: Qt.rgba(1, 1, 1, 0.1)

                            Row {
                                id: chip
                                x: 4
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 8

                                ArtworkImage {
                                    width: 28
                                    height: 28
                                    circular: true
                                    squiggly: false
                                    source: member.imageUrl
                                    placeholderSymbol: "person"
                                }
                                StyledText {
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: member.isCurrentUser ? qsTr("%1 (you)").arg(member.name) : member.name
                                    color: "white"
                                }
                                Rectangle {
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: member.isOwner
                                    width: hostLabel.implicitWidth + 12
                                    height: 20
                                    radius: 10
                                    color: Qt.rgba(1, 1, 1, 0.9)

                                    StyledText {
                                        id: hostLabel
                                        anchors.centerIn: parent
                                        text: qsTr("Host")
                                        font.pixelSize: Appearance.fontSize.smallest
                                        font.weight: Font.Bold
                                        color: "#141414"
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // the link to invite more
            Flow {
                width: parent.width
                spacing: 8

                PanelButton {
                    objectName: "jamInviteButton"
                    variant: TextButton.Tonal
                    symbol: root.copied ? "check" : "link"
                    text: root.copied ? qsTr("Link Copied") : qsTr("Copy Invite Link")
                    enabled: Jam.inviteLink.length > 0
                    onClicked: {
                        App.copyToClipboard(Jam.inviteLink)
                        root.copied = true
                        copiedReset.restart()
                    }
                }
                PanelButton {
                    variant: TextButton.Tonal
                    symbol: Jam.isOwner ? "stop_circle" : "logout"
                    text: Jam.isOwner ? qsTr("End Jam") : qsTr("Leave Jam")
                    enabled: !Jam.busy
                    onClicked: Jam.leave()
                }
            }
            Timer {
                id: copiedReset
                interval: 2000
                onTriggered: root.copied = false
            }

            // what the jam plays
            Column {
                width: parent.width
                spacing: 8
                visible: Jam.hasNowPlaying

                StyledText {
                    text: qsTr("Now Playing in the Jam")
                    font.pixelSize: Appearance.fontSize.smaller
                    font.weight: Font.Medium
                    color: root.secondaryText
                }
                ImmersiveQueueRow {
                    width: parent.width
                    song: Jam.nowPlaying
                    current: true
                    scheme: root.scheme
                }
                Row {
                    anchors.horizontalCenter: parent.horizontalCenter
                    spacing: 12
                    visible: Jam.canControl

                    JamTransport {
                        symbol: "skip_previous"
                        tooltip: qsTr("Previous")
                        onClicked: Jam.skipPrevious()
                    }
                    JamTransport {
                        objectName: "jamPlayPause"
                        symbol: Jam.paused ? "play_arrow" : "pause"
                        tooltip: Jam.paused ? qsTr("Play") : qsTr("Pause")
                        onClicked: Jam.togglePause()
                    }
                    JamTransport {
                        symbol: "skip_next"
                        tooltip: qsTr("Next")
                        onClicked: Jam.skipNext()
                    }
                }
            }

            // what comes next
            Column {
                width: parent.width
                spacing: 4
                visible: Jam.upNext.count > 0

                StyledText {
                    bottomPadding: 4
                    text: qsTr("Next in the Jam")
                    font.pixelSize: Appearance.fontSize.smaller
                    font.weight: Font.Medium
                    color: root.secondaryText
                }
                Repeater {
                    model: Jam.upNext

                    delegate: ImmersiveQueueRow {
                        required property int index
                        width: jamColumn.width
                        song: Jam.upNext.at(index)
                        scheme: root.scheme
                        // the jam's queue is played by its host, not here
                        enabled: false
                    }
                }
            }

            StyledText {
                width: parent.width
                wrapMode: Text.Wrap
                text: Jam.hasNowPlaying
                      ? qsTr("Add songs with \"Add to Jam\" in a song's menu.")
                      : qsTr("Add songs with \"Add to Jam\" in a song's menu. What the jam plays shows here when it's your jam.")
                font.pixelSize: Appearance.fontSize.smaller
                color: root.secondaryText
            }
        }
    }

    // what went wrong, over everything
    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 16
        width: Math.min(parent.width - 32, errorText.implicitWidth + 32)
        height: errorText.implicitHeight + 20
        radius: 14
        color: Qt.rgba(0.6, 0.1, 0.12, 0.92)
        Reveal.shown: Jam.error.length > 0

        StyledText {
            id: errorText
            anchors.centerIn: parent
            width: Math.min(implicitWidth, parent.width - 32)
            wrapMode: Text.Wrap
            text: Jam.error
            color: "white"
        }
        TapHandler {
            onTapped: Jam.clearError()
        }
    }
}
