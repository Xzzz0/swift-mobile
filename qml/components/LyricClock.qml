import QtQuick
import Swift

// where the song is, in milliseconds, for words and dots that light up as it
// plays. the player's position only arrives a few times a second, so between
// reports the clock keeps its own time; it never steps back for a report a
// little behind it, only for a seek.
QtObject {
    id: root

    /// ticking only while something shows it
    property bool running: false
    property real nowMs: 0

    property real reportedMs: 0
    property double reportedAt: 0

    function report() {
        root.reportedMs = Player.livePositionMs
        root.reportedAt = Date.now()
        if (!Player.playing || root.reportedMs > root.nowMs || root.nowMs - root.reportedMs > 400) {
            root.nowMs = root.reportedMs
        }
    }

    onRunningChanged: if (running) { report(); nowMs = reportedMs }

    property Connections reports: Connections {
        target: Player
        enabled: root.running
        function onLivePositionChanged() { root.report() }
        function onPlayingChanged() { root.report() }
    }

    property FrameAnimation ticks: FrameAnimation {
        running: root.running && Player.playing
        onTriggered: {
            // no further than a second past the last report, in case the
            // reports stop
            const guess = root.reportedMs + Math.min(Date.now() - root.reportedAt, 1000)
            if (guess > root.nowMs) {
                root.nowMs = guess
            }
        }
    }
}
