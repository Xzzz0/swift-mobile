pragma ComponentBehavior: Bound
import QtQuick
import Swift

// material 3 segmented buttons, drawn the way end4 draws its tab groups: a
// pill track, and the choice as a filled pill that slides to the chosen
// segment with a little overshoot. a segment's hover and press tint lies
// under that pill, so the pill slides over it, not beneath.
Item {
    id: root

    property list<Segment> segments
    property int currentIndex: -1
    property MaterialScheme scheme: Appearance.colors
    property color trackColor: scheme.surfaceContainerHigh
    property color indicatorColor: scheme.secondaryContainer
    property color contentColor: scheme.onSurfaceVariant
    property color selectedContentColor: scheme.onSecondaryContainer
    property real segmentHeight: 36
    property real horizontalPadding: 14
    property real iconSize: 20
    /// 0 sizes each segment to its content
    property real segmentWidth: 0
    /// a segment with only a glyph unfolds sideways under the pointer to
    /// show its name, in place of a tooltip
    property bool expandOnHover: false
    readonly property real inset: 4

    /// a segment was chosen; the owner decides whether currentIndex follows
    signal activated(int index)

    /// a width for the segments to share out between them, or 0 for their own
    property real fillWidth: 0
    readonly property real naturalWidth: {
        let sum = 2 * inset
        for (let index = 0; index < repeater.count; ++index) {
            sum += repeater.itemAt(index)?.implicitWidth ?? 0
        }
        return sum
    }
    readonly property real stretch: repeater.count > 0 ? Math.max(0, fillWidth - naturalWidth) / repeater.count : 0

    implicitWidth: row.implicitWidth + 2 * inset
    implicitHeight: segmentHeight + 2 * inset

    // the pill slides from one segment to another. its first placement jumps
    // straight there, and so does a choice its owner settles as it is built
    // (the immersive player picks its panel in its own onCompleted): until
    // everything built with it has completed, nothing has been seen to move
    property Item selectedSegment: null
    property bool built: false
    property bool sliding: false
    property int placedIndex: -1
    Component.onCompleted: {
        placedIndex = currentIndex
        selectedSegment = currentIndex >= 0 ? repeater.itemAt(currentIndex) : null
        // a page replaced as soon as it was built takes this with it
        Qt.callLater(() => {
            if (root)
                root.built = true
        })
    }
    onCurrentIndexChanged: {
        sliding = built && placedIndex >= 0 && currentIndex >= 0
        placedIndex = currentIndex
        selectedSegment = currentIndex >= 0 ? repeater.itemAt(currentIndex) : null
        if (sliding) {
            slid.restart()
        }
    }
    // the pill slides only on its way to another segment; a segment unfolding
    // under the pointer resizes it as it goes, without a lagging spring
    Timer {
        id: slid
        interval: Appearance.motion(500) + 50
        onTriggered: root.sliding = false
    }

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: root.trackColor
    }

    // each segment's hover and press tint, under the pill
    Repeater {
        id: tints
        model: repeater.count

        delegate: Rectangle {
            id: tint

            required property int index
            readonly property RippleButton segment: repeater.count > index ? repeater.itemAt(index) as RippleButton : null

            x: segment ? row.x + segment.x : 0
            y: root.inset
            width: segment ? segment.width : 0
            height: root.segmentHeight
            radius: height / 2
            color: segment && segment.hovered ? Appearance.fadeable(root.scheme.layer1Hover, "transparent")
                                              : Appearance.fadeable("transparent", root.scheme.layer1Hover)

            Behavior on color {
                ElementMoveFastColor {}
            }

            Ripple {
                id: ripple
                anchors.fill: parent
                cornerRadius: tint.radius
                color: root.scheme.layer1Active
            }

            Connections {
                target: tint.segment
                function onPressed() {
                    ripple.start(tint.segment.pressX, tint.segment.pressY)
                }
                function onReleased() {
                    ripple.release()
                }
                function onCanceled() {
                    ripple.release()
                }
            }
        }
    }

    Rectangle {
        id: indicator
        objectName: "selectionIndicator"

        readonly property Item target: root.selectedSegment

        visible: target !== null
        x: target ? row.x + target.x : 0
        y: root.inset
        width: target ? target.width : 0
        height: root.segmentHeight
        radius: height / 2
        color: root.indicatorColor

        Behavior on x {
            enabled: root.sliding
            ElementMove {}
        }
        Behavior on width {
            enabled: root.sliding
            ElementMove {}
        }
    }

    Row {
        id: row
        x: root.inset
        y: root.inset

        Repeater {
            id: repeater
            model: root.segments
            onItemAdded: (index, item) => {
                if (index === root.currentIndex) root.selectedSegment = item
            }
            onItemRemoved: (index, item) => {
                if (root.selectedSegment === item) root.selectedSegment = null
            }

            delegate: RippleButton {
                id: segment

                required property int index
                required property Segment modelData
                readonly property bool selected: index === root.currentIndex
                readonly property color foreground: selected ? root.selectedContentColor : root.contentColor

                width: root.segmentWidth > 0 ? root.segmentWidth : implicitWidth + root.stretch
                height: root.segmentHeight
                leftPadding: root.horizontalPadding
                rightPadding: root.horizontalPadding
                topPadding: 0
                bottomPadding: 0
                scheme: root.scheme
                enabled: modelData.enabled
                buttonRadius: height / 2
                colBackground: "transparent"
                // its tint and ripple are drawn under the pill (tints)
                colBackgroundHover: "transparent"
                rippleEnabled: false
                tooltip: root.expandOnHover ? "" : modelData.tooltip
                onClicked: root.activated(index)
                // unfolds to show its name while the pointer is on it
                readonly property bool unfolded: root.expandOnHover && hovered && modelData.text.length === 0
                                                 && modelData.tooltip.length > 0

                contentItem: Item {
                    // the name sits beside the row, not in it: a row passes
                    // over what starts with no width, and the name starts folded
                    implicitWidth: content.implicitWidth + nameBox.width
                    implicitHeight: content.implicitHeight

                    // the name, unfolding beside the glyph
                    Item {
                        id: nameBox
                        objectName: "segmentName"
                        x: content.x + content.width
                        anchors.verticalCenter: parent.verticalCenter
                        visible: root.expandOnHover && width > 0.5
                        clip: true
                        width: segment.unfolded ? name.implicitWidth : 0
                        height: name.implicitHeight

                        Behavior on width {
                            enabled: !Appearance.reduceMotion
                            ElementMove {}
                        }

                        StyledText {
                            id: name
                            leftPadding: 7
                            anchors.verticalCenter: parent.verticalCenter
                            text: segment.modelData.tooltip
                            font.pixelSize: Appearance.fontSize.smallie
                            font.weight: Font.Medium
                            color: segment.foreground
                            opacity: segment.unfolded ? 1 : 0

                            Behavior on opacity {
                                NumberAnimation { duration: Appearance.duration(160) }
                            }
                        }
                    }

                    Row {
                        id: content
                        x: (parent.width - parent.implicitWidth) / 2
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: segment.modelData.text.length > 0 ? 6 : 0

                        MaterialSymbol {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: segment.modelData.symbol.length > 0
                            text: segment.modelData.symbol
                            iconSize: root.iconSize
                            fill: segment.selected ? 1 : 0
                            color: segment.foreground

                            Behavior on color {
                                ElementMoveFastColor {}
                            }
                        }
                        StyledText {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: segment.modelData.text.length > 0
                            text: segment.modelData.text
                            font.pixelSize: Appearance.fontSize.smallie
                            font.weight: Font.Medium
                            color: segment.foreground

                            Behavior on color {
                                ElementMoveFastColor {}
                            }
                        }
                    }
                }
            }
        }
    }
}
