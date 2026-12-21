import QtQuick
import Swift

// laid over a panel whose sound the spotify app never lets through swift:
// the panel goes dim and takes no touch, and says why
Item {
    id: root

    property MaterialScheme scheme: PlayerStyle.darkScheme
    readonly property bool shown: SpotifyApp.enabled

    anchors.fill: parent
    visible: shown

    // keeps the dimmed panel from being used
    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        onWheel: (wheel) => wheel.accepted = true
    }

    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.topMargin: 12
        width: Math.min(parent.width - 32, note.implicitWidth + 32)
        height: note.implicitHeight + 20
        radius: Appearance.rounding.normal
        color: root.scheme.secondaryContainer

        Text {
            id: note
            anchors.centerIn: parent
            width: Math.min(implicitWidth, root.width - 64)
            text: qsTr("Swift plays through the Spotify app (Settings, Debugging), so this does not reach the sound.")
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
            color: root.scheme.onSecondaryContainer
            font.family: Appearance.fontFamily
            font.pixelSize: Appearance.fontSize.small
        }
    }
}
