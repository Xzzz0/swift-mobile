pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import Swift

// the first start: which of spotify and a jellyfin server the music comes
// from, and then the steps of the one chosen, with the way back to the
// question always in sight (UiState.setupService).
Flickable {
    id: root

    readonly property string service: UiState.setupService
    readonly property bool asking: service.length === 0
    readonly property real sideMargin: App.mobile ? 20 : 36

    function choose(service: string) {
        Jellyfin.active = service === "jellyfin"
        UiState.setupService = service
    }

    // a phone gives this the whole screen; elsewhere it starts below the top
    // bar, which floats over the page with no background of its own
    topMargin: App.mobile ? UiState.safeTop : Appearance.sizes.topBarHeight
    // android tells the status bar's height only once the first page stands
    onTopMarginChanged: if (contentY <= 0) contentY = -topMargin
    // the keyboard takes the lower half of a phone
    bottomMargin: Math.max(UiState.safeBottom, UiState.keyboardHeight)
    contentHeight: Math.max(height - topMargin - bottomMargin, column.y + column.implicitHeight + 24)
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: StyledScrollBar { topPadding: 3 + root.topMargin }

    // a login half done, or one the server no longer takes, goes on where it
    // was rather than asking again
    Component.onCompleted: {
        if (UiState.setupService.length > 0) {
            return
        }
        if (Jellyfin.active && Jellyfin.server.length > 0) {
            UiState.setupService = "jellyfin"
        } else if (!Jellyfin.active && (Session.libraryConnected || Session.connected || Session.libraryClientId.length > 0)) {
            UiState.setupService = "spotify"
        }
    }

    onServiceChanged: {
        contentY = -topMargin
        if (!Appearance.performanceMode) {
            arrive.restart()
        }
    }
    ParallelAnimation {
        id: arrive
        NumberAnimation { target: column; property: "opacity"; from: 0; to: 1; duration: 220; easing.type: Easing.OutCubic }
        NumberAnimation { target: slide; property: "x"; from: root.asking ? -36 : 36; to: 0; duration: Appearance.motion(380); easing.type: Easing.BezierSpline; easing.bezierCurve: Appearance.curves.emphasizedDecel }
    }

    // the field being typed in stays clear of the keyboard
    Connections {
        target: UiState
        function onKeyboardHeightChanged() {
            const field = root.Window.activeFocusItem
            if (UiState.keyboardHeight > 0 && field) {
                const top = field.mapToItem(root.contentItem, 0, 0).y
                const seen = root.height - root.topMargin - UiState.keyboardHeight
                root.contentY = Math.max(-root.topMargin, Math.min(root.contentHeight - root.height + root.bottomMargin,
                                                                   top - root.topMargin - seen / 3))
            }
        }
    }

    component Choice: RippleButton {
        id: choice

        property string symbol
        property string shape
        property string detail

        width: parent ? parent.width : 0
        implicitHeight: Math.max(108, words.implicitHeight + 40)
        buttonRadius: Appearance.rounding.veryLarge
        colBackground: Appearance.colors.surfaceContainerHigh
        colBackgroundHover: Appearance.colors.secondaryContainer

        contentItem: Item {
            ShapeIcon {
                id: choiceIcon
                x: 8
                anchors.verticalCenter: parent.verticalCenter
                size: 60
                iconSize: 30
                shape: choice.shape
                symbol: choice.symbol
                hovered: choice.hovered
                color: Appearance.colors.primary
                iconColor: Appearance.colors.onPrimary
            }
            Column {
                id: words
                anchors.left: choiceIcon.right
                anchors.leftMargin: 18
                anchors.right: go.left
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                spacing: 3

                TitleText {
                    text: choice.text
                    font.pixelSize: Appearance.fontSize.huge
                }
                StyledText {
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: choice.detail
                    color: Appearance.colors.onSurfaceVariant
                }
            }
            MaterialSymbol {
                id: go
                anchors.right: parent.right
                anchors.rightMargin: 4
                anchors.verticalCenter: parent.verticalCenter
                text: "chevron_right"
                iconSize: 24
                color: Appearance.colors.onSurfaceVariant
            }
        }
    }

    component Step: Row {
        id: step
        property int number
        property string title
        property string detail
        default property alias content: extra.data

        spacing: 14
        width: parent ? parent.width : 560

        Rectangle {
            width: 28
            height: 28
            radius: 14
            color: Appearance.colors.secondaryContainer

            StyledText {
                anchors.centerIn: parent
                text: step.number
                font.weight: Font.Bold
                font.pixelSize: Appearance.fontSize.smallie
                color: Appearance.colors.onSecondaryContainer
            }
        }
        Column {
            width: step.width - 42
            spacing: 4

            StyledText {
                width: parent.width
                topPadding: 3
                wrapMode: Text.Wrap
                text: step.title
                font.pixelSize: Appearance.fontSize.normal
                font.weight: Font.DemiBold
            }
            StyledText {
                width: parent.width
                text: step.detail
                wrapMode: Text.Wrap
                color: Appearance.colors.onSurfaceVariant
                font.pixelSize: Appearance.fontSize.small
            }
            Column {
                id: extra
                width: parent.width
                topPadding: 4
                spacing: 4
            }
        }
    }

    Stickers {
        y: -root.topMargin
        width: root.width
        height: Math.max(root.height, root.contentHeight + root.topMargin)
        key: "setup"
        count: 6
    }

    ToolbarButton {
        objectName: "setupBack"
        x: root.sideMargin - 6
        y: 12
        visible: !root.asking
        z: 2
        effect: ToolbarButton.NudgeLeft
        symbol: "arrow_back"
        onClicked: UiState.setupService = ""
        tooltip: qsTr("Back")
    }

    Column {
        id: column
        anchors.horizontalCenter: parent.horizontalCenter
        y: root.asking ? Math.max(48, (root.height - root.topMargin - root.bottomMargin - implicitHeight) * 0.4) : 78
        width: Math.min(520, root.width - 2 * root.sideMargin)
        spacing: 20
        transform: Translate { id: slide }

        // --- which one ---------------------------------------------------------

        Image {
            visible: root.asking
            width: 68
            height: 68
            source: "qrc:/qt/qml/Swift/resources/swift-icon.png"
            sourceSize: Qt.size(136, 136)
            smooth: true
        }
        Column {
            visible: root.asking
            width: parent.width
            spacing: 8

            TitleText {
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("Where is your music?")
                font.pixelSize: Appearance.fontSize.display
                font.weight: Font.Bold
            }
            StyledText {
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("Pick one to start. You can add the other any time in Settings.")
                font.pixelSize: Appearance.fontSize.normal
                color: Appearance.colors.onSurfaceVariant
            }
        }
        Column {
            visible: root.asking
            width: parent.width
            topPadding: 8
            spacing: 12

            Choice {
                objectName: "setupSpotify"
                text: "Spotify"
                symbol: "graphic_eq"
                shape: "sunny"
                detail: qsTr("Stream with your Premium account")
                onClicked: root.choose("spotify")
            }
            Choice {
                objectName: "setupJellyfin"
                text: "Jellyfin"
                symbol: "dns"
                shape: "clover4"
                detail: qsTr("Play the songs on your own server")
                onClicked: root.choose("jellyfin")
            }
        }

        // --- jellyfin ----------------------------------------------------------

        Column {
            visible: root.service === "jellyfin"
            width: parent.width
            spacing: 8

            TitleText {
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("Sign in to Jellyfin")
                font.pixelSize: Appearance.fontSize.headline
                font.weight: Font.Bold
            }
            StyledText {
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("Enter your server's address, then your name and password. With Quick Connect you need no password here.")
                color: Appearance.colors.onSurfaceVariant
            }
        }
        JellyfinLogin {
            id: jellyfin
            visible: root.service === "jellyfin"
            width: parent.width
        }

        // --- spotify: the library, then playback --------------------------------

        Column {
            visible: root.service === "spotify"
            width: parent.width
            spacing: 8

            TitleText {
                width: parent.width
                wrapMode: Text.Wrap
                text: Session.libraryConnected ? qsTr("Now connect playback") : qsTr("Connect your library")
                font.pixelSize: Appearance.fontSize.headline
                font.weight: Font.Bold
            }
            StyledText {
                width: parent.width
                wrapMode: Text.Wrap
                text: Session.libraryConnected
                      ? qsTr("Your library is here. Spotify asks for a second login so Swift can play the songs. This one needs Premium.")
                      : qsTr("Spotify only lets Swift in through an app of your own. It is free, and you set it up once.")
                color: Appearance.colors.onSurfaceVariant
            }
        }
        Column {
            visible: root.service === "spotify" && !Session.libraryConnected
            width: parent.width
            spacing: 18

            Step {
                number: 1
                title: qsTr("Create a Spotify app")
                detail: qsTr("Choose Create app, and select Web API if Spotify asks.")

                TextButton {
                    variant: TextButton.Tonal
                    symbol: "open_in_new"
                    text: qsTr("Open Spotify Dashboard")
                    onClicked: App.openUrl("https://developer.spotify.com/dashboard")
                }
            }
            Step {
                number: 2
                title: qsTr("Add Swift's address")
                detail: qsTr("Paste it under Redirect URIs in the app's settings, then save.")

                StyledText {
                    width: parent.width
                    wrapMode: Text.WrapAnywhere
                    text: Session.redirectUri
                    font.family: Appearance.monoFontFamily
                    font.pixelSize: Appearance.fontSize.smallie
                }
                TextButton {
                    variant: TextButton.Tonal
                    symbol: "content_copy"
                    text: qsTr("Copy Address")
                    onClicked: {
                        App.copyToClipboard(Session.redirectUri)
                        UiState.toastRequested(qsTr("Address copied"))
                    }
                }
            }
            Step {
                number: 3
                title: qsTr("Paste your Client ID")
                detail: qsTr("It is in the app's settings. You do not need the Client Secret.")

                OutlinedTextField {
                    id: clientId
                    width: parent.width
                    placeholder: qsTr("Spotify Client ID")
                    text: Session.libraryClientId
                    onTextEdited: Session.libraryClientId = text
                    onAccepted: Session.beginLibraryLogin()
                }
            }
        }
        TextButton {
            visible: root.service === "spotify"
            width: parent.width
            implicitHeight: 52
            text: Session.libraryConnected ? qsTr("Connect Playback") : qsTr("Connect Library")
            busy: Session.loginInProgress
            enabled: !Session.loginInProgress && (Session.libraryConnected ? !Session.connected : Session.libraryClientId.trim().length > 0)
            onClicked: Session.libraryConnected ? Session.beginPlaybackLogin() : Session.beginLibraryLogin()
        }
    }
}
