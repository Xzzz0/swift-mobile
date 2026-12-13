pragma ComponentBehavior: Bound
import QtQuick
import Swift

// a setting that is one of a few choices: its name, then the choices as
// segmented buttons (end4's ConfigSelectionArray).
Item {
    id: root

    property string text
    property alias segments: choices.segments
    property alias currentIndex: choices.currentIndex
    signal activated(int index)

    width: parent ? parent.width : 0
    /// the choices go under the name where they do not fit beside it
    readonly property bool stacked: label.implicitWidth + choices.naturalWidth + 30 > width
    implicitHeight: stacked ? label.implicitHeight + choices.implicitHeight + 24 : Math.max(52, choices.implicitHeight + 12)
    opacity: enabled ? 1 : 0.38

    StyledText {
        id: label
        x: 12
        y: root.stacked ? 8 : (root.height - height) / 2
        width: root.stacked ? root.width - 24 : choices.x - 24
        text: root.text
        elide: Text.ElideRight
    }

    SegmentedControl {
        id: choices
        anchors.right: parent.right
        anchors.rightMargin: 6
        y: root.stacked ? label.height + 16 : (root.height - height) / 2
        // the widest of them only just fit a phone
        horizontalPadding: root.width < 400 ? 9 : 14
        segmentHeight: App.mobile ? 40 : 32
        fillWidth: App.mobile && root.stacked ? root.width - 2 * anchors.rightMargin : 0
        enabled: root.enabled
        onActivated: (index) => root.activated(index)
    }
}
