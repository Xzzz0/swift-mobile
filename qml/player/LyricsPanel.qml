pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import Swift

// the lyrics column (LyricsPanel): the current line full size and bright, the
// rest smaller and faded, kept in the middle as the song moves. a line seeks
// when clicked, if the lyrics are synchronised.
Item {
    id: root

    /// under the immersive player: the lines change, nothing scrolls
    property bool suspended: false
    property MaterialScheme scheme: Appearance.colors

    Column {
        anchors.centerIn: parent
        Reveal.shown: Player.loadingLyrics
        spacing: 12
        LoadingSpinner { anchors.horizontalCenter: parent.horizontalCenter }
        StyledText {
            text: qsTr("Loading lyrics…")
            color: root.scheme.onSurfaceVariant
        }
    }

    EmptyState {
        anchors.centerIn: parent
        width: parent.width - 32
        Reveal.shown: !Player.loadingLyrics && !Player.hasLyrics
        symbol: "lyrics"
        title: qsTr("Lyrics Unavailable")
        description: Player.lyricsMessage.length > 0 ? Player.lyricsMessage : "i guess bro"
    }

    ListView {
        id: list
        anchors.fill: parent
        Reveal.shown: !Player.loadingLyrics && Player.hasLyrics
        model: Player.lyrics
        spacing: 22
        topMargin: 18
        bottomMargin: 18
        leftMargin: 24
        rightMargin: 24
        clip: true
        // dragged past either end, it stretches and springs back
        boundsBehavior: Flickable.DragAndOvershootBounds
        cacheBuffer: 2000
        // a step moves every line at once; each then springs from where it
        // was to its new place, the ones nearest the sung line first, so the
        // column arrives as a wave rather than a block
        signal stepped(real delta)

        ScrollBar.vertical: StyledScrollBar {}

        // scrolled by hand, the column stays where it was put while it is
        // read, and goes back to the sung line 2.5 seconds after the last
        // scroll
        property bool browsing: false
        onMovementStarted: {
            list.browsing = true
            resume.stop()
        }
        onMovementEnded: resume.restart()
        Timer {
            id: resume
            objectName: "lyricsResume"
            interval: 2500
            onTriggered: {
                list.browsing = false
                list.follow(true)
            }
        }

        function follow(animated: bool) {
            const index = Player.activeLyricIndex
            if (list.browsing) {
                return
            }
            if (index < 0 || root.suspended) {
                return
            }
            const item = list.itemAtIndex(index)
            if (!item) {
                scroll.stop()
                list.positionViewAtIndex(index, ListView.Center)
                return
            }
            const target = Math.max(list.originY - list.topMargin,
                                    Math.min(item.y + item.height / 2 - list.height / 2,
                                             list.contentHeight + list.originY - list.height + list.bottomMargin))
            const delta = target - list.contentY
            scroll.stop()
            // with reduced motion the column scrolls there on a plain ease
            // out, every line together, rather than as a wave
            if (animated && Appearance.reduceMotion && !Appearance.performanceMode) {
                scroll.to = target
                scroll.start()
                return
            }
            list.contentY = target
            if (animated && !Appearance.reduceMotion) {
                list.stepped(delta)
            }
        }

        NumberAnimation {
            id: scroll
            target: list
            property: "contentY"
            duration: 420
            easing.type: Easing.OutCubic
        }

        Connections {
            target: Player
            function onActiveLyricIndexChanged() { list.follow(true) }
        }
        Connections {
            target: root
            function onSuspendedChanged() { if (!root.suspended) list.follow(false) }
        }

        delegate: Item {
            id: line

            required property int index
            required property string words
            required property int startTimeMs
            required property var timedWords
            required property int endTimeMs
            required property bool interlude
            readonly property bool active: !Player.lyricsSynchronized || Player.activeLyricIndex === index
            // timed word by word: each word lights up as it is sung
            readonly property bool karaoke: !interlude && timedWords.length > 0

            width: list.width - list.leftMargin - list.rightMargin
            height: interlude ? dots.height : karaoke ? karaokeLine.implicitHeight : text.implicitHeight

            property real lag: 0
            transform: Translate { y: line.lag }

            Connections {
                target: list
                function onStepped(delta: real) {
                    line.lag += delta
                    settle.restart()
                }
            }
            SequentialAnimation {
                id: settle
                // a gentle ripple: a short stagger and a small overshoot
                PauseAnimation { duration: Math.min(Math.abs(line.index - Player.activeLyricIndex), 8) * 16 }
                NumberAnimation { target: line; property: "lag"; to: 0; duration: 560; easing.type: Easing.OutBack; easing.overshoot: 0.6 }
            }


            StyledText {
                id: text
                width: parent.width
                transformOrigin: Item.TopLeft
                text: line.words.length > 0 ? line.words : "♪"
                visible: !line.karaoke && !line.interlude
                wrapMode: Text.Wrap
                font.pixelSize: 22
                font.weight: Font.Bold
                color: root.scheme.onSurface
                // the sung line grows on a spring, or with reduced motion on
                // the plain ease out the column scrolls with
                property real springing: line.active ? 1 : 19 / 22
                property real eased: line.active ? 1 : 19 / 22
                scale: Appearance.reduceMotion ? eased : springing
                opacity: line.active ? 1 : 0.34

                Behavior on springing {
                    enabled: !root.suspended && !Appearance.reduceMotion
                    Bounce {}
                }
                Behavior on eased {
                    enabled: !root.suspended && Appearance.reduceMotion && !Appearance.performanceMode
                    NumberAnimation { duration: 420; easing.type: Easing.OutCubic }
                }
                Behavior on opacity {
                    enabled: !root.suspended
                    NumberAnimation { duration: Appearance.duration(280); easing.type: Easing.InOutQuad }
                }
            }

            InterludeDots {
                id: dots
                visible: line.interlude
                startTimeMs: line.startTimeMs
                endTimeMs: line.endTimeMs
                active: line.interlude && line.active && Player.lyricsSynchronized && !root.suspended
                dotSize: 12
                color: root.scheme.onSurface
            }

            KaraokeLine {
                id: karaokeLine
                visible: line.karaoke
                width: parent.width
                transformOrigin: Item.TopLeft
                timedWords: line.karaoke ? line.timedWords : []
                active: line.active && Player.lyricsSynchronized && !root.suspended
                pixelSize: 22
                color: root.scheme.onSurface
                scale: text.scale
                opacity: text.opacity
            }

            MouseArea {
                anchors.fill: parent
                enabled: Player.lyricsSynchronized
                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                onClicked: {
                    // a line picked is where to go, at once
                    resume.stop()
                    list.browsing = false
                    Player.seekToLyricLine(line.index)
                }
            }
        }

        footer: StyledText {
            topPadding: 18
            text: qsTr("Lyrics provided by ") + Player.lyricsProvider
            font.pixelSize: Appearance.fontSize.smaller
            color: root.scheme.outline
        }
    }
}
