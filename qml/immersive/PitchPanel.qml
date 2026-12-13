pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Templates as T
import Swift

// the pitch panel (PitchPanel): the key moved live, up or down in semitones,
// the way the sleep timer is laid out. a wavy ring fills with how far the key
// has gone, the figure in it rolls, − and + step a semitone (the wheel over
// the ring does too), the slider moves it in halves, and a few common shifts
// are a click away. it sets the same pitch as Sound's, which only applies
// while tempo keeps the original pitch, so moving it here turns that back on.
Item {
    id: root

    property MaterialScheme scheme: PlayerStyle.darkScheme
    readonly property color secondaryText: Qt.rgba(1, 1, 1, 0.6)
    readonly property list<real> shifts: [-12, -5, 0, 5, 12]
    readonly property real maximum: 12
    /// what is heard: nothing while the speed carries the pitch
    readonly property real pitch: Sound.preservesPitch ? Sound.pitch : 0
    readonly property bool modified: Math.abs(pitch) > 0.001

    // the figure rolls the way the key went
    property bool falling: false

    function shift(semitones: real) {
        const next = Math.max(-maximum, Math.min(maximum, Math.round(semitones * 2) / 2))
        if (!Sound.preservesPitch) {
            Sound.preservesPitch = true
        }
        if (next === Sound.pitch) {
            return
        }
        falling = next < Sound.pitch
        Sound.pitch = next
    }

    function formatted(semitones: real): string {
        const rounded = Math.round(semitones * 2) / 2
        if (Math.abs(rounded) < 0.001) {
            return "0"
        }
        return (rounded > 0 ? "+" : "−") + Math.abs(rounded)
    }

    implicitHeight: column.implicitHeight + 44

    component StepButton: IconButton {
        scheme: root.scheme
        size: 44
        iconSize: 22
        iconColor: "white"
        colBackground: Qt.rgba(1, 1, 1, 0.08)
        colBackgroundHover: Qt.rgba(1, 1, 1, 0.14)
        colRipple: Qt.rgba(1, 1, 1, 0.24)
        autoRepeat: true
    }

    Column {
        id: column
        y: 44
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(parent.width, 380)
        spacing: 18

        // how far the key has moved, in figures and as a wavy ring that
        // fills toward an octave either way
        Item {
            id: dial
            anchors.horizontalCenter: parent.horizontalCenter
            width: 236
            height: 236

            SquiggleRing {
                anchors.fill: parent
                color: root.pitch < 0 ? root.scheme.tertiary : root.scheme.primary
                trackColor: Qt.rgba(1, 1, 1, 0.14)
                thickness: 5
                amplitude: 3
                wavelength: 24
                progress: Math.min(1, Math.abs(root.pitch) / root.maximum)

                Behavior on progress {
                    NumberAnimation { duration: Appearance.duration(320); easing.type: Easing.OutCubic }
                }
                Behavior on color {
                    ColorAnimation { duration: Appearance.duration(240) }
                }
            }

            Column {
                anchors.centerIn: parent
                spacing: 6

                RollingText {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: root.formatted(root.pitch)
                    pixelSize: 48
                    weight: Font.Bold
                    rounded: true
                    countsDown: root.falling
                    color: "white"
                }
                StyledText {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: root.modified ? qsTr("semitones") : qsTr("original key")
                    color: root.secondaryText
                    animateChange: true
                    changeDistanceY: 0
                }
            }

            WheelHandler {
                onWheel: (event) => {
                    const step = event.angleDelta.y > 0 ? 1 : (event.angleDelta.y < 0 ? -1 : 0)
                    if (step !== 0) {
                        root.shift(root.pitch + step)
                    }
                }
            }
        }

        // a semitone at a time either side, and the slider between them
        Item {
            width: parent.width
            height: 44

            StepButton {
                id: down
                objectName: "pitchDownButton"
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                symbol: "remove"
                tooltip: qsTr("Pitch Down")
                enabled: root.pitch > -root.maximum
                onClicked: root.shift(root.pitch - 1)
            }
            StyledSlider {
                anchors.left: down.right
                anchors.leftMargin: 12
                anchors.right: up.left
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                scheme: root.scheme
                from: -root.maximum
                to: root.maximum
                stepSize: 0.5
                value: root.pitch
                trackThickness: 10
                snapMode: T.Slider.SnapAlways
                onMoved: root.shift(value)
            }
            StepButton {
                id: up
                objectName: "pitchUpButton"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                symbol: "add"
                tooltip: qsTr("Pitch Up")
                enabled: root.pitch < root.maximum
                onClicked: root.shift(root.pitch + 1)
            }
        }

        SegmentedControl {
            width: parent.width
            segmentWidth: (width - 2 * inset) / root.shifts.length
            scheme: root.scheme
            trackColor: Qt.rgba(1, 1, 1, 0.08)
            indicatorColor: Qt.rgba(1, 1, 1, 0.92)
            contentColor: Qt.rgba(1, 1, 1, 0.8)
            selectedContentColor: "#141414"
            currentIndex: root.shifts.indexOf(root.pitch)
            segments: [
                Segment { text: "−12" },
                Segment { text: "−5" },
                Segment { text: "0" },
                Segment { text: "+5" },
                Segment { text: "+12" }
            ]
            onActivated: (index) => root.shift(root.shifts[index])
        }

        Column {
            width: parent.width
            spacing: 8

            TextButton {
                anchors.horizontalCenter: parent.horizontalCenter
                scheme: root.scheme
                symbol: "restart_alt"
                text: qsTr("Original Key")
                colBackground: Qt.rgba(1, 1, 1, 0.14)
                colBackgroundHover: Qt.rgba(1, 1, 1, 0.2)
                colRipple: Qt.rgba(1, 1, 1, 0.24)
                labelColor: "white"
                enabled: root.modified
                onClicked: root.shift(0)
            }

            StyledText {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: Sound.preservesPitch
                    ? qsTr("changes the key live without touching the speed")
                    : qsTr("the key follows the speed right now; moving it here turns Keep Original Pitch back on")
                wrapMode: Text.Wrap
                font.pixelSize: Appearance.fontSize.smaller
                color: root.secondaryText
                animateChange: true
                changeDistanceY: 0
            }
        }
    }
}
