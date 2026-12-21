pragma ComponentBehavior: Bound
import QtQuick
import Swift

// the immersive player (FullscreenPlayerView): the cover's colours poured over
// the window, what is playing, one of lyrics, the queue, the sleep timer,
// Sound or the pitch beside it, and the spectrum along the bottom. it is always dark, and
// while it is open the keys drive playback: space, ←/→ to seek, ↑/↓ for the
// volume, and Esc to leave.
FocusScope {
    id: root

    signal closeRequested()

    property MaterialScheme scheme: PlayerStyle.darkScheme
    property real windowControlsTopInset: 0
    /// a phone builds it before it is opened, and keeps it once closed
    property bool open: true
    /// it is opening or closing: the backdrop holds still, which leaves a
    /// phone's gpu the shape alone to draw
    property bool moving: false
    /// on a phone the panel bar is folded to the panel shown, until tapped
    property bool switcherOpen: false

    readonly property bool lyricsAvailable: Player.loadingLyrics || (Player.hasLyrics && Player.lyrics.count > 0)
    /// the switch's segments, in order; "" is the artwork alone
    readonly property list<string> panels: ["", "lyrics", "queue", "jam", "sleep", "audio", "pitch", "tv"]

    /// what the layout makes room for beside the artwork. a phone has no
    /// room for both, so there the cover must not show before an open panel
    property string panel: App.mobile ? resolvedPanel(Settings.immersivePlayerPanel) : ""
    /// what the panel area shows: the panel, or the one still sliding away
    property string shownPanel
    property real panelOpacity: 1
    /// how far the panel sits off to the right of its place, 0 to 1
    property real panelShift: 0
    /// true while a panel arrives or leaves, so the layout eases rather than
    /// snapping; resizing the window still snaps
    property bool layoutMoving: false

    /// the tour tells of the player as a whole before any one panel
    property bool introducing: false
    property string firstPanel

    readonly property bool usesPanelLayout: panel.length > 0
    readonly property bool showsSpectrum: Settings.visualizersEnabled && Settings.immersiveVisualizer && !Settings.circularVisualizer

    readonly property real metadataWidth: Math.max(300, Math.min(400, width * 0.32))
    readonly property real horizontalPadding: Math.max(28, Math.min(64, width * 0.05))
    readonly property real rowSpace: Math.min(1250, width - 2 * horizontalPadding)
    readonly property real gap: Math.max(32, Math.min(72, width * 0.055))
    readonly property bool sideBySide: usesPanelLayout && rowSpace >= 900
    readonly property bool panelOnly: usesPanelLayout && !sideBySide
    /// an open panel has the foot of a phone's screen to itself
    readonly property bool spectrumShown: showsSpectrum && !(App.mobile && panelOnly)
    readonly property real panelWidth: sideBySide ? Math.min(540, (rowSpace - gap) / 2) : rowSpace
    readonly property real nowPlayingWidth: sideBySide ? Math.min(500, rowSpace - gap - panelWidth) : Math.min(620, rowSpace)
    readonly property real rowWidth: sideBySide ? nowPlayingWidth + gap + panelWidth : nowPlayingWidth
    readonly property real panelHeight: App.mobile ? immersiveLayout.contentHeight - miniPlayer.height - 12
                                                  : Math.min(520, immersiveLayout.contentHeight)
    // where the panel stands when shown, worked out from the panel layout
    // whether or not it is in use, so a panel sliding away keeps its track
    readonly property real panelX: sideBySide ? (width - rowWidth) / 2 + nowPlayingWidth + gap
                                              : (width - panelWidth) / 2
    readonly property real panelSlide: Math.min(140, panelWidth * 0.3)
    /// the mac's traffic lights stay over the top-left corner
    /// a phone has one corner of the screen no more than the other
    readonly property bool insetLeft: App.mobile || !Settings.windowControlsOnRight
    readonly property bool insetRight: App.mobile || Settings.windowControlsOnRight
    readonly property real titleBarInset: App.macOS ? Math.max(28, SafeArea.margins.top) : windowControlsTopInset

    component LayoutMotion: NumberAnimation {
        duration: Appearance.motion(500)
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Appearance.curves.expressiveDefaultSpatial
    }

    function resolvedPanel(preference: string): string {
        if (preference === "artwork" || panels.indexOf(preference) < 0) {
            return ""
        }
        return preference === "lyrics" && !lyricsAvailable ? "" : preference
    }

    // a panel opening slides in from the right, fading in, while the cover
    // and its controls move aside for it; closing, it slides back out,
    // fading, as they return to the middle. one panel for another fades
    // across where it stands. a change the player makes on its own, such as
    // lyrics going missing, is not remembered as the person's choice.
    property string pendingPanel
    property bool pendingRemembers: true

    function swapPanel(next: string, remembers: bool) {
        if (next === panel && !swap.running && !leavePanel.running) {
            return
        }
        pendingPanel = next
        pendingRemembers = remembers
        swap.stop()
        enterPanel.stop()
        leavePanel.stop()
        if (next.length > 0 && panel.length === 0) {
            commitPanel()
            if (shownPanel !== next) {
                shownPanel = next
                panelOpacity = 0
                panelShift = 1
            }
            enterPanel.start()
        } else if (next.length === 0) {
            commitPanel()
            leavePanel.start()
        } else {
            swap.start()
        }
    }

    function commitPanel() {
        if (pendingRemembers) {
            Settings.immersivePlayerPanel = pendingPanel.length > 0 ? pendingPanel : "artwork"
        }
        if (pendingPanel.length > 0 !== usesPanelLayout) {
            layoutMoving = true
            settle.restart()
        }
        panel = pendingPanel
    }

    ParallelAnimation {
        id: enterPanel
        LayoutMotion { target: root; property: "panelShift"; to: 0 }
        NumberAnimation { target: root; property: "panelOpacity"; to: 1; duration: Appearance.duration(320); easing.type: Easing.OutCubic }
    }

    SequentialAnimation {
        id: leavePanel
        ParallelAnimation {
            LayoutMotion { target: root; property: "panelShift"; to: 1 }
            NumberAnimation { target: root; property: "panelOpacity"; to: 0; duration: Appearance.duration(260); easing.type: Easing.OutQuad }
        }
        ScriptAction {
            script: if (root.panel.length === 0) root.shownPanel = ""
        }
    }

    SequentialAnimation {
        id: swap
        NumberAnimation {
            target: root
            property: "panelOpacity"
            to: 0
            duration: Appearance.duration(160)
            easing.type: Easing.OutQuad
        }
        ScriptAction {
            script: {
                root.commitPanel()
                root.shownPanel = root.pendingPanel
                root.panelShift = 0
            }
        }
        NumberAnimation {
            target: root
            property: "panelOpacity"
            to: 1
            duration: Appearance.duration(380)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Appearance.curves.emphasizedDecel
        }
    }

    Timer {
        id: settle
        interval: 520
        onTriggered: root.layoutMoving = false
    }

    onLyricsAvailableChanged: {
        if (!lyricsAvailable && panel === "lyrics") {
            swapPanel("", false)
        } else if (lyricsAvailable && panel.length === 0 && Settings.immersivePlayerPanel === "lyrics") {
            swapPanel("lyrics", false)
        }
    }

    /// everything where it belongs as it opens, with nothing left sliding
    function arrive() {
        swap.stop()
        enterPanel.stop()
        leavePanel.stop()
        panel = resolvedPanel(Settings.immersivePlayerPanel)
        firstPanel = panel
        introducing = Tour.unread("player")
        shownPanel = panel
        panelOpacity = 1
        panelShift = 0
        if (open) {
            forceActiveFocus()
        }
    }

    Component.onCompleted: arrive()
    onOpenChanged: if (open) arrive()

    Keys.onPressed: (event) => {
        switch (event.key) {
        case Qt.Key_Space:
            Player.togglePlayback()
            break
        case Qt.Key_Escape:
            root.closeRequested()
            break
        case Qt.Key_Left:
            Player.seekBy(-10000)
            break
        case Qt.Key_Right:
            Player.seekBy(10000)
            break
        case Qt.Key_Up:
            Player.setVolume(Math.min(Player.volume + 0.05, 1))
            break
        case Qt.Key_Down:
            Player.setVolume(Math.max(Player.volume - 0.05, 0))
            break
        default:
            return
        }
        event.accepted = true
    }

    ImmersiveLayout {
        id: immersiveLayout
        windowWidth: root.width
        windowHeight: root.height - UiState.safeBottom - (topBar.height - immersiveLayout.topBarHeight)
        // a phone has no room to spare for it: there it plays behind the
        // controls, and the cover is as big with it as without
        showsSpectrum: root.spectrumShown && !App.mobile
        showsPanel: root.sideBySide
        circular: Settings.visualizersEnabled && Settings.immersiveVisualizer && Settings.circularVisualizer
    }

    LiquidBackdrop {
        id: backdrop
        anchors.fill: parent
        shown: root.visible && !root.moving
    }

    // a click anywhere empty takes the keys back from whatever had them
    TapHandler {
        onTapped: root.forceActiveFocus()
    }

    // --- top bar -------------------------------------------------------------------

    Item {
        id: topBar
        z: 1
        width: parent.width
        height: Math.max(immersiveLayout.topBarHeight, immersiveClose.y + immersiveClose.height + 2)

        DragHandler {
            enabled: !App.mobile
            target: null
            grabPermissions: PointerHandler.CanTakeOverFromAnything
            onActiveChanged: if (active) root.Window.window.startSystemMove()
        }
        TapHandler {
            enabled: !App.mobile
            acceptedButtons: Qt.LeftButton
            onDoubleTapped: {
                const window = root.Window.window
                window.visibility === Window.Maximized ? window.showNormal() : window.showMaximized()
            }
        }

        IconButton {
            id: immersiveClose
            objectName: "immersiveCloseButton"
            anchors.left: parent.left
            anchors.leftMargin: App.mobile ? 16 : 24
            y: Math.max(18, (root.insetLeft ? root.titleBarInset : 0) + 6)
            scheme: root.scheme
            symbol: App.mobile ? "keyboard_arrow_down" : "close"
            size: App.mobile ? 42 : 34
            iconSize: App.mobile ? 26 : 18
            iconColor: "white"
            colBackground: Qt.rgba(1, 1, 1, 0.12)
            colBackgroundHover: Qt.rgba(1, 1, 1, 0.2)
            colRipple: Qt.rgba(1, 1, 1, 0.24)
            backgroundItem.border.width: 1
            backgroundItem.border.color: Qt.rgba(1, 1, 1, 0.14)
            tooltip: qsTr("Close Immersive Player")
            onClicked: root.closeRequested()
        }

        // on a phone the bar folds to the panel shown: eight glyphs in a row
        // crowd the top. a tap unfolds it, picking a panel folds it again
        IconButton {
            id: switcherFolded
            objectName: "immersiveSwitcherFolded"
            anchors.right: parent.right
            anchors.rightMargin: 16
            y: switcher.y
            Reveal.shown: App.mobile && !root.switcherOpen
            scheme: root.scheme
            symbol: switcher.segments[Math.max(0, switcher.currentIndex)].symbol
            size: 42
            iconSize: 21
            iconColor: "#141414"
            colBackground: Qt.rgba(1, 1, 1, 0.92)
            colBackgroundHover: "white"
            colRipple: Qt.rgba(0, 0, 0, 0.12)
            tooltip: qsTr("Show Panels")
            onClicked: {
                root.switcherOpen = true
                switcherFold.restart()
            }
        }
        Timer {
            id: switcherFold
            interval: 6000
            onTriggered: root.switcherOpen = false
        }

        SegmentedControl {
            id: switcher
            objectName: "immersiveSwitcher"
            Reveal.shown: !App.mobile || root.switcherOpen
            anchors.right: parent.right
            anchors.rightMargin: App.mobile ? 16 : 24
            y: Math.max(18, (root.insetRight ? root.titleBarInset : 0) + 6)
            scheme: root.scheme
            segmentHeight: App.mobile ? 34 : 30
            horizontalPadding: App.mobile ? 9 : 12
            iconSize: 19
            trackColor: Qt.rgba(1, 1, 1, 0.12)
            indicatorColor: Qt.rgba(1, 1, 1, 0.92)
            contentColor: Qt.rgba(1, 1, 1, 0.86)
            selectedContentColor: "#141414"
            currentIndex: root.panels.indexOf(root.panel)
            expandOnHover: !App.mobile
            segments: [
                Segment { symbol: "image"; tooltip: qsTr("Artwork") },
                Segment { symbol: "lyrics"; tooltip: qsTr("Lyrics"); enabled: root.lyricsAvailable },
                Segment { symbol: "queue_music"; tooltip: qsTr("Playing Next") },
                // a wi-fi jam takes jellyfin too; spotify's jam is offered beside it
                Segment { symbol: "groups"; tooltip: qsTr("Jam") },
                Segment { symbol: "bedtime"; tooltip: qsTr("Sleep Timer") },
                Segment { symbol: "tune"; tooltip: qsTr("Sound") },
                Segment { symbol: "piano"; tooltip: qsTr("Pitch") },
                Segment { symbol: "tv"; tooltip: qsTr("Play on a TV") }
            ]
            onActivated: (index) => {
                const next = root.panels[index]
                if (next !== "lyrics" || root.lyricsAvailable) {
                    root.swapPanel(next, true)
                }
                root.switcherOpen = false
            }
        }

        LoadingSpinner {
            anchors.horizontalCenter: switcher.visible ? switcher.horizontalCenter : switcherFolded.horizontalCenter
            anchors.bottom: switcher.visible ? switcher.top : switcherFolded.top
            anchors.bottomMargin: 2
            width: 12
            height: 12
            Reveal.shown: Player.loadingLyrics
            running: visible
            color: "white"
            trackColor: Qt.rgba(1, 1, 1, 0.16)
        }
    }

    // --- content -------------------------------------------------------------------

    Item {
        id: content
        z: 1
        y: topBar.height
        width: parent.width
        height: immersiveLayout.contentHeight

        ImmersiveNowPlaying {
            id: nowPlaying
            objectName: "immersiveNowPlaying"
            Reveal.shown: Player.hasSong && !root.panelOnly
            layout: immersiveLayout
            moving: root.moving
            metadataWidth: Math.min(root.metadataWidth, root.nowPlayingWidth)
            animateLayout: root.layoutMoving
            scheme: root.scheme
            width: root.nowPlayingWidth
            x: (content.width - root.rowWidth) / 2
            anchors.verticalCenter: parent.verticalCenter

            Behavior on x {
                enabled: root.layoutMoving
                LayoutMotion {}
            }
        }

        Loader {
            id: panelHost
            objectName: "immersivePanel"
            visible: Player.hasSong && root.shownPanel.length > 0 && opacity > 0
            x: root.panelX + root.panelShift * root.panelSlide
            width: root.panelWidth
            height: root.panelHeight
            anchors.verticalCenter: App.mobile ? undefined : parent.verticalCenter
            opacity: root.panelOpacity
            // the jam asks the server how it is going for as long as it is there
            active: Player.hasSong && root.shownPanel.length > 0 && (root.open || root.shownPanel !== "jam")
            sourceComponent: {
                switch (root.shownPanel) {
                case "lyrics": return lyrics
                case "queue": return queue
                case "sleep": return sleep
                case "audio": return sound
                case "pitch": return pitch
                case "jam": return jam
                case "tv": return tv
                default: return null
                }
            }
        }

        // a panel covers the cover and its controls on a phone, which keeps
        // the small player under it; a tap there brings them back
        PlayerBar {
            id: miniPlayer
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            width: parent.width - 24
            visible: App.mobile && Player.hasSong && root.panelOnly
            scheme: root.scheme
            onImmersiveRequested: root.swapPanel("", true)
        }

        EmptyState {
            anchors.centerIn: parent
            Reveal.shown: !Player.hasSong
            scheme: root.scheme
            symbol: "music_note"
            title: qsTr("Nothing Playing")
            description: qsTr("Choose a song to open the immersive player.")
        }
    }

    Component {
        id: lyrics
        ImmersiveLyrics {
            scheme: root.scheme
        }
    }
    Component {
        id: queue
        ImmersiveQueue {
            scheme: root.scheme
        }
    }
    Component {
        id: sleep
        SleepTimerPanel {
            scheme: root.scheme
        }
    }
    Component {
        id: jam
        Item {
            id: jamHub
            // spotify's own jam while one runs, else the one on the wi-fi
            property bool spotify: Jam.active

            Loader {
                anchors.fill: parent
                sourceComponent: jamHub.spotify && !WifiJam.active ? spotifyJam : wifiJam
            }
            Component {
                id: wifiJam
                Item {
                    WifiJamPanel {
                        anchors.fill: parent
                        opacity: SpotifyApp.enabled ? 0.38 : 1
                        scheme: root.scheme
                        offersSpotifyJam: Jam.available
                        onSpotifyJamRequested: jamHub.spotify = true
                    }
                    SpotifyAppNotice {
                        scheme: root.scheme
                    }
                }
            }
            Component {
                id: spotifyJam
                JamPanel {
                    scheme: root.scheme
                    onWifiJamRequested: jamHub.spotify = false
                }
            }
        }
    }
    Component {
        id: tv
        Item {
            TvPanel {
                anchors.fill: parent
                opacity: SpotifyApp.enabled ? 0.38 : 1
                scheme: root.scheme
            }
            SpotifyAppNotice {
                scheme: root.scheme
            }
        }
    }
    Component {
        id: pitch
        Item {
            PitchPanel {
                anchors.fill: parent
                opacity: SpotifyApp.enabled ? 0.38 : 1
                scheme: root.scheme
            }
            SpotifyAppNotice {
                scheme: root.scheme
            }
        }
    }
    Component {
        id: sound
        // Sound is taller than the panel on short windows, so it scrolls
        Flickable {
            id: soundScroll
            contentHeight: soundPanel.implicitHeight + 24
            boundsBehavior: Flickable.StopAtBounds
            clip: true

            SoundPanel {
                id: soundPanel
                y: 12
                width: soundScroll.width
                opacity: SpotifyApp.enabled ? 0.38 : 1
                scheme: root.scheme
            }
            SpotifyAppNotice {
                scheme: root.scheme
            }
        }
    }

    // --- spectrum ------------------------------------------------------------------

    SpectrumView {
        // fades in and out with the setting, and dims beside a panel
        visible: opacity > 0
        objectName: "immersiveSpectrum"
        x: App.mobile ? 16 : 42
        y: App.mobile ? root.height - UiState.safeBottom - height - 8
                      : content.y + content.height + immersiveLayout.spectrumSpacing
        width: parent.width - 2 * x
        height: App.mobile ? 120 : immersiveLayout.spectrumHeight
        kind: SpectrumView.Immersive
        wave: Settings.visualizerShape === "wave"
        sensitivity: Settings.visualizerSensitivity
        active: Player.playing && root.spectrumShown
        opacity: !root.spectrumShown ? 0 : App.mobile ? 0.5 : (root.usesPanelLayout ? 0.74 : 1)

        Behavior on opacity {
            NumberAnimation { duration: Appearance.duration(240); easing.type: Easing.OutQuad }
        }
    }

    TourTip {
        objectName: "playerTip"
        anchors.horizontalCenter: parent.horizontalCenter
        y: topBar.height + 8
        z: 3
        width: Math.min(560, root.width - 24)
        scheme: root.scheme
        place: !root.open || !Player.hasSong ? ""
             : root.introducing && root.panel === root.firstPanel ? "player"
             : root.panel.length > 0 ? "player." + root.panel : ""
    }
}
