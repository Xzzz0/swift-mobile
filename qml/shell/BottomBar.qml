pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Shapes
import Swift

// the phone's navigation: a bar with a hollow in its top edge, over which the
// chosen destination rides in a bubble. a tap sends the hollow there, and a
// finger slid along the bar takes it along, to whatever it is let go over.
// everything else the sidebar holds is behind the last one.
Item {
    id: root

    signal moreRequested()

    /// the drawer behind the last destination is open
    property bool moreOpen: false

    readonly property list<string> titles: [qsTr("Home"), qsTr("Search"), qsTr("Songs"), qsTr("Playlists"), qsTr("More")]
    readonly property list<string> symbols: ["home", "search", "music_note", "library_music", "menu"]
    readonly property real cell: width / titles.length

    /// -1 for pages that are opened from any of them: albums and artists
    readonly property int current: {
        if (moreOpen) {
            return 4
        }
        switch (Library.page) {
        case Library.Page.Home: return 0
        case Library.Page.Search: return 1
        case Library.Page.Songs: return 2
        case Library.Page.Playlists:
        case Library.Page.PinnedPlaylists:
        case Library.Page.Playlist: return 3
        case Library.Page.LocalFiles:
        case Library.Page.LocalTracks: return 4
        default: return -1
        }
    }
    /// the destination last chosen, which those pages leave as it is
    property int shown: 0
    onCurrentChanged: if (current >= 0) shown = current
    Component.onCompleted: if (current >= 0) shown = current

    /// where a sliding finger is, or -1
    property real finger: -1
    readonly property real target: finger >= 0 ? Math.max(cell / 2, Math.min(width - cell / 2, finger))
                                               : (shown + 0.5) * cell
    /// the middle of the hollow and its bubble
    property real at: target
    Behavior on at {
        enabled: !Appearance.performanceMode
        SpringAnimation { spring: 5; damping: 0.36; epsilon: 0.2 }
    }
    /// it dips on its way and comes up again as it gets there
    readonly property real lift: 1 - 0.5 * Math.min(1, Math.abs(target - at) / Math.max(1, cell))

    function go(index: int) {
        switch (index) {
        case 0: Library.showHome(); break
        case 1: Library.showSearch(); break
        case 2: Library.showSavedSongs(); break
        case 3: Library.showPlaylists(); break
        default: moreRequested()
        }
    }

    implicitHeight: 64 + UiState.safeBottom

    Shape {
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer

        ShapePath {
            id: edge
            readonly property real depth: 37 * root.lift

            fillColor: Appearance.colors.layer0
            strokeColor: Qt.alpha(Appearance.colors.outlineVariant, 0.6)
            strokeWidth: 1
            // starting and ending off the screen: at the outer destinations
            // the hollow reaches past the bar's corners
            startX: -80
            startY: 0
            PathLine { x: root.at - 52; y: 0 }
            PathCubic {
                control1X: root.at - 30; control1Y: 0
                control2X: root.at - 33; control2Y: edge.depth
                x: root.at; y: edge.depth
            }
            PathCubic {
                control1X: root.at + 33; control1Y: edge.depth
                control2X: root.at + 30; control2Y: 0
                x: root.at + 52; y: 0
            }
            PathLine { x: root.width + 80; y: 0 }
            PathLine { x: root.width + 80; y: root.height + 2 }
            PathLine { x: -80; y: root.height + 2 }
            PathLine { x: -80; y: 0 }
        }
    }

    Rectangle {
        id: bubble
        objectName: "navigationBubble"
        width: 48
        height: 48
        radius: 24
        x: root.at - 24
        y: 4 - 24 + (1 - root.lift) * 26
        color: Appearance.colors.primary
        scale: touch.pressed ? 1.1 : 1

        Behavior on scale {
            enabled: !Appearance.performanceMode
            Bounce {}
        }
    }

    Repeater {
        model: root.titles.length

        delegate: Item {
            id: destination

            required property int index
            /// how far the bubble has taken this one's icon up, 0 to 1
            readonly property real raised: Math.max(0, 1 - Math.abs((index + 0.5) * root.cell - root.at) / (root.cell * 0.62))

            objectName: "destination" + index
            x: index * root.cell
            width: root.cell
            height: 64

            Accessible.role: Accessible.PageTab
            Accessible.name: root.titles[index]
            Accessible.selected: root.shown === index
            Accessible.onPressAction: root.go(index)

            MaterialSymbol {
                id: icon
                x: (parent.width - width) / 2
                // from its place in the bar to the bubble's middle
                y: 22 - height / 2 + destination.raised * (bubble.y + 24 - 22)
                text: root.symbols[destination.index]
                iconSize: 24
                fill: destination.raised > 0.5 ? 1 : 0
                color: destination.raised > 0.5 ? Appearance.colors.onPrimary : Appearance.colors.onSurfaceVariant
            }
            StyledText {
                anchors.horizontalCenter: parent.horizontalCenter
                y: 39 + 3 * destination.raised
                text: root.titles[destination.index]
                font.pixelSize: Appearance.fontSize.smaller
                font.weight: root.shown === destination.index ? Font.DemiBold : Font.Medium
                color: root.shown === destination.index ? Appearance.colors.onSurface : Appearance.colors.onSurfaceVariant
            }
        }
    }

    MouseArea {
        id: touch

        property real startX
        property bool sliding: false

        // the bubble stands out over the bar, and can be taken by the top
        y: -12
        width: parent.width
        height: 64 + 12
        preventStealing: true
        onPressed: (mouse) => {
            startX = mouse.x
            sliding = false
        }
        onPositionChanged: (mouse) => {
            if (!sliding && Math.abs(mouse.x - startX) > 10) {
                sliding = true
            }
            if (sliding) {
                root.finger = Math.max(0, mouse.x)
            }
        }
        onReleased: (mouse) => {
            const index = Math.max(0, Math.min(root.titles.length - 1, Math.floor(mouse.x / root.cell)))
            root.go(index)
            root.finger = -1
        }
        onCanceled: root.finger = -1
    }
}
