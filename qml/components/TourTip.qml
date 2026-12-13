pragma ComponentBehavior: Bound
import QtQuick
import Swift

// the tour's word on the part of the app it sits in: a card that comes up a
// moment after `place` is first opened. nothing waits for it: the app goes on
// working around it, and going elsewhere puts it away too.
Item {
    id: root

    /// a key of Tour.tips; "" while nothing is to be explained
    property string place
    property MaterialScheme scheme: Appearance.colors
    /// what the card tells of, kept while it fades away
    property string shown
    property bool open: false
    readonly property var tip: Tour.tips[shown] ?? null

    implicitHeight: card.implicitHeight
    height: implicitHeight
    visible: opacity > 0
    opacity: open ? 1 : 0

    function settle() {
        if (open && place !== shown) {
            dismiss()
        }
        // long enough to pass through without being spoken to
        if (Tour.unread(place)) {
            arrive.restart()
        } else {
            arrive.stop()
        }
    }

    function dismiss() {
        open = false
        Tour.markRead(shown)
    }

    onPlaceChanged: settle()
    Component.onCompleted: settle()
    Connections {
        target: Settings
        function onSeenTipsChanged() { root.settle() }
        function onTipsEnabledChanged() {
            if (!Settings.tipsEnabled) {
                root.open = false
            }
            root.settle()
        }
    }
    Timer {
        id: arrive
        interval: 900
        onTriggered: {
            if (!root.open && Tour.unread(root.place)) {
                root.shown = root.place
                root.open = true
            }
        }
    }

    Behavior on opacity {
        NumberAnimation { duration: Appearance.duration(200); easing.type: Easing.OutCubic }
    }

    HintCard {
        id: card
        objectName: "tourCard"
        width: parent.width
        scheme: root.scheme
        open: root.open
        shape: root.tip?.shape ?? "cookie9"
        symbol: root.tip?.symbol ?? ""
        title: root.tip?.title ?? ""
        body: root.tip?.body ?? ""

        TextButton {
            objectName: "tourOff"
            scheme: root.scheme
            variant: TextButton.Text
            labelColor: root.scheme.onPrimaryContainer
            text: qsTr("Turn off tips")
            onClicked: Settings.tipsEnabled = false
        }
        TextButton {
            objectName: "tourDone"
            scheme: root.scheme
            text: qsTr("Got it")
            onClicked: root.dismiss()
        }
    }
}
