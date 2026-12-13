import QtQuick
import Swift

// a card that says something about the app without stopping it: a shape, a
// title, a few words and the buttons put into it.
Rectangle {
    id: root

    property MaterialScheme scheme: Appearance.colors
    property bool open: true
    property string shape: "cookie9"
    property string symbol
    property string title
    property string body
    default property alias buttons: actions.data

    implicitHeight: content.implicitHeight + 28
    height: implicitHeight
    radius: Appearance.rounding.large
    color: scheme.primaryContainer
    transform: Translate {
        y: root.open ? 0 : 18
        Behavior on y {
            ElementMove {}
        }
    }

    // what lies under the card is not tapped through it
    MouseArea {
        anchors.fill: parent
    }

    Column {
        id: content
        x: 16
        y: 14
        width: parent.width - 32
        spacing: 10

        Row {
            width: parent.width
            spacing: 14

            ShapeIcon {
                id: icon
                size: 46
                iconSize: 24
                shape: root.shape
                symbol: root.symbol
                color: root.scheme.primary
                iconColor: root.scheme.onPrimary
            }
            Column {
                width: parent.width - icon.width - parent.spacing
                spacing: 3

                TitleText {
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: root.title
                    font.pixelSize: Appearance.fontSize.large
                    color: root.scheme.onPrimaryContainer
                }
                StyledText {
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: root.body
                    font.pixelSize: Appearance.fontSize.small
                    color: root.scheme.onPrimaryContainer
                }
            }
        }
        Row {
            id: actions
            anchors.right: parent.right
            spacing: 4
        }
    }
}
