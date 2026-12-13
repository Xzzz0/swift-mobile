pragma ComponentBehavior: Bound
import QtQuick
import Swift

// a lyric line timed word by word (LyricsModel's timedWords): while it is
// sung each word lights up from left to right as it is sung, the words still
// to come faint.
Flow {
    id: root

    /// the line's words, each a list of {text, startTimeMs, endTimeMs}
    property var timedWords: []
    /// the line being sung: only then do its words light up one by one
    property bool active: false
    property color color: "white"
    property int pixelSize: 22
    property int fontWeight: Font.Bold
    /// how bright the words still to come are, against the sung ones
    property real unsungOpacity: 0.4

    readonly property real nowMs: clock.nowMs

    LyricClock {
        id: clock
        running: root.active && root.visible
    }

    spacing: space.advanceWidth(" ")

    FontMetrics {
        id: space
        font.family: Appearance.fontFamily
        font.pixelSize: root.pixelSize
        font.weight: root.fontWeight
    }

    Repeater {
        model: root.timedWords

        // a word's syllables stay together on one line
        delegate: Row {
            id: word

            required property var modelData

            Repeater {
                model: word.modelData

                delegate: Item {
                    id: syllable

                    required property var modelData
                    readonly property real start: modelData.startTimeMs
                    readonly property real end: modelData.endTimeMs
                    // 0 still to come, 1 sung; a line not being sung shows
                    // whole, as a line-timed one does
                    readonly property real sung: !root.active ? 1
                        : root.nowMs >= end ? 1
                        : root.nowMs <= start ? 0
                        : (root.nowMs - start) / Math.max(1, end - start)

                    implicitWidth: unsung.implicitWidth
                    implicitHeight: unsung.implicitHeight
                    // the word being sung rises a touch
                    property real lift: root.active && sung > 0 && sung < 1 ? -2 : 0
                    transform: Translate { y: syllable.lift }
                    Behavior on lift {
                        enabled: !Appearance.reduceMotion && !Appearance.performanceMode
                        NumberAnimation { duration: 180; easing.type: Easing.OutQuad }
                    }

                    StyledText {
                        id: unsung
                        text: syllable.modelData.text
                        font.pixelSize: root.pixelSize
                        font.weight: root.fontWeight
                        color: root.color
                        opacity: root.unsungOpacity
                        visible: syllable.sung < 1
                    }

                    // the sung part, wiped in over the faint word
                    Item {
                        width: Math.ceil(unsung.implicitWidth * syllable.sung)
                        height: unsung.implicitHeight
                        clip: syllable.sung < 1
                        visible: syllable.sung > 0

                        StyledText {
                            text: syllable.modelData.text
                            font.pixelSize: root.pixelSize
                            font.weight: root.fontWeight
                            color: root.color
                        }
                    }
                }
            }
        }
    }
}
