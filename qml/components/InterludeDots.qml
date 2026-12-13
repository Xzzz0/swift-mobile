pragma ComponentBehavior: Bound
import QtQuick
import Swift

// a break in the singing (LyricsModel's interlude lines): three dots that
// light up one after another as it passes, breathing while they wait, and
// shrink away just as the words come back.
Row {
    id: root

    property real startTimeMs: 0
    property real endTimeMs: 0
    /// the break playing now: only then do the dots light up
    property bool active: false
    property color color: "white"
    property real dotSize: 14

    LyricClock {
        id: clock
        running: root.active && root.visible
    }

    // 0 at the break's start, 1 at its end
    readonly property real progress: !active ? 0
        : Math.max(0, Math.min(1, (clock.nowMs - startTimeMs) / Math.max(1, endTimeMs - startTimeMs)))
    // 1 until the last moments of the break, then down to 0 as the words come
    readonly property real leaving: !active ? 1
        : Math.max(0, Math.min(1, (endTimeMs - clock.nowMs) / 350))

    spacing: dotSize * 0.6
    height: dotSize * 2
    opacity: 0.25 + 0.75 * leaving
    transformOrigin: Item.Left
    scale: (0.7 + 0.3 * leaving) * breath

    property real breath: 1
    SequentialAnimation on breath {
        running: root.active && Player.playing && !Appearance.reduceMotion && !Appearance.performanceMode
        loops: Animation.Infinite
        onRunningChanged: if (!running) root.breath = 1
        NumberAnimation { to: 1.12; duration: 1100; easing.type: Easing.InOutSine }
        NumberAnimation { to: 1; duration: 1100; easing.type: Easing.InOutSine }
    }

    Repeater {
        model: 3

        delegate: Rectangle {
            id: dot

            required property int index
            // each dot fills its own third of the break
            readonly property real lit: Math.max(0, Math.min(1, root.progress * 3 - index))

            y: (root.height - height) / 2
            width: root.dotSize
            height: root.dotSize
            radius: width / 2
            color: root.color
            opacity: 0.28 + 0.72 * lit
            scale: 0.85 + 0.15 * lit
        }
    }
}
