pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import Swift

// a phone's settings: a list that says how each thing stands now, and a page
// for whatever is tapped. back goes from the page to the list, and from there
// out (SettingsDialog).
Item {
    id: root

    signal closeRequested()

    /// SettingsPages' page, or -1 for the list
    property int page: -1
    property list<string> titles
    property list<string> symbols
    property list<string> shapes

    readonly property bool listing: page < 0
    /// the page left, drawn until it has gone
    property int drawn: 0

    onPageChanged: {
        if (page >= 0) {
            drawn = page
            scroller.contentY = 0
        }
        if (!Appearance.performanceMode) {
            arrive.restart()
        }
    }

    function summary(page: int): string {
        switch (page) {
        case 0: return Settings.visualizersEnabled ? qsTr("On") : qsTr("Off")
        case 1: return Settings.livingBackdrop ? qsTr("Moves with the music") : qsTr("Still")
        case 2: return (Settings.crossfadeEnabled ? qsTr("Crossfade %1 s").arg(Settings.crossfadeDurationSeconds) : qsTr("No crossfade"))
                       + ", " + Settings.streamingQuality + " kbps"
        case 3: return LocalFiles.sources.length > 0 ? qsTr("Folders and files: %1").arg(LocalFiles.sources.length) : qsTr("Nothing added yet")
        case 4: return Settings.themeMode === "light" ? qsTr("Light") : Settings.themeMode === "dark" ? qsTr("Dark") : qsTr("Follows the phone")
        case 5: return Settings.performanceMode ? qsTr("No animations") : Settings.reduceMotion ? qsTr("Reduced motion") : qsTr("Everything moves")
        default: return Updater.version.length > 0 ? qsTr("Swift %1 is here").arg(Updater.version) : "Swift " + App.version
        }
    }

    component Entry: RippleButton {
        id: entry

        required property int target
        property bool first: false
        property bool last: false

        width: parent ? parent.width : 0
        implicitHeight: 72
        leftPadding: 14
        rightPadding: 14
        buttonRadius: Appearance.rounding.unsharpenMore
        backgroundItem.topLeftRadius: first ? Appearance.rounding.large : Appearance.rounding.unsharpenMore
        backgroundItem.topRightRadius: backgroundItem.topLeftRadius
        backgroundItem.bottomLeftRadius: last ? Appearance.rounding.large : Appearance.rounding.unsharpenMore
        backgroundItem.bottomRightRadius: backgroundItem.bottomLeftRadius
        colBackground: Appearance.colors.layer1
        objectName: "settingsEntry" + target
        onClicked: root.page = target

        contentItem: Item {
            ShapeIcon {
                id: entryIcon
                anchors.verticalCenter: parent.verticalCenter
                size: 42
                iconSize: 22
                shape: root.shapes[entry.target] ?? ""
                symbol: root.symbols[entry.target] ?? ""
            }
            Column {
                anchors.left: entryIcon.right
                anchors.leftMargin: 16
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: 1

                StyledText {
                    width: parent.width
                    elide: Text.ElideRight
                    text: root.titles[entry.target] ?? ""
                    font.pixelSize: Appearance.fontSize.large
                    font.weight: Font.Medium
                }
                StyledText {
                    width: parent.width
                    elide: Text.ElideRight
                    text: root.summary(entry.target)
                    font.pixelSize: Appearance.fontSize.smallie
                    color: Appearance.colors.onSurfaceVariant
                }
            }
        }
    }

    component Group: Column {
        id: group
        property list<int> pages

        width: parent ? parent.width : 0
        spacing: 2

        Repeater {
            model: group.pages

            Entry {
                required property int modelData
                required property int index
                target: modelData
                first: index === 0
                last: index === group.pages.length - 1
            }
        }
    }

    ParallelAnimation {
        id: arrive
        NumberAnimation { target: body; property: "opacity"; from: 0; to: 1; duration: 200; easing.type: Easing.OutCubic }
        NumberAnimation { target: body; property: "x"; from: root.listing ? -32 : 32; to: 0; duration: Appearance.motion(340); easing.type: Easing.BezierSpline; easing.bezierCurve: Appearance.curves.emphasizedDecel }
    }

    Item {
        id: header
        width: parent.width
        height: 72

        ToolbarButton {
            id: back
            objectName: "settingsBack"
            x: 12
            anchors.verticalCenter: parent.verticalCenter
            shape: "cookie6"
            effect: ToolbarButton.NudgeLeft
            symbol: "arrow_back"
            tooltip: qsTr("Back")
            onClicked: root.listing ? root.closeRequested() : root.page = -1
        }
        TitleText {
            objectName: "settingsTitle"
            anchors.left: back.right
            anchors.leftMargin: 14
            anchors.right: parent.right
            anchors.rightMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            elide: Text.ElideRight
            text: root.listing ? qsTr("Settings") : root.titles[root.page] ?? ""
            font.pixelSize: Appearance.fontSize.headline
            font.weight: Font.Bold
        }
    }

    Item {
        id: body
        y: header.height
        width: parent.width
        height: parent.height - header.height

        Flickable {
            objectName: "settingsList"
            anchors.fill: parent
            visible: root.listing
            // the tour's card does not keep the last of them from being reached
            contentHeight: list.implicitHeight + 24 + (tip.open ? tip.height + 12 : 0)
            boundsBehavior: Flickable.StopAtBounds
            clip: true

            Column {
                id: list
                x: 16
                y: 4
                width: parent.width - 32
                spacing: 16

                // where the music comes from: what most come here for first
                RippleButton {
                    id: account
                    objectName: "settingsEntry6"
                    width: parent.width
                    implicitHeight: 92
                    leftPadding: 16
                    rightPadding: 16
                    buttonRadius: Appearance.rounding.veryLarge
                    colBackground: Appearance.colors.primaryContainer
                    colBackgroundHover: Appearance.colors.primaryContainer
                    onClicked: root.page = 6

                    contentItem: Item {
                        Item {
                            id: face
                            anchors.verticalCenter: parent.verticalCenter
                            width: 56
                            height: 56

                            ArtworkImage {
                                anchors.fill: parent
                                visible: Library.profileArtworkUrl.toString().length > 0
                                circular: true
                                source: Library.profileArtworkUrl
                                placeholderSymbol: "person"
                            }
                            ShapeIcon {
                                anchors.fill: parent
                                visible: Library.profileArtworkUrl.toString().length === 0
                                size: 56
                                iconSize: 28
                                shape: root.shapes[6] ?? ""
                                symbol: Jellyfin.active ? "dns" : "person"
                                color: Appearance.colors.primary
                                iconColor: Appearance.colors.onPrimary
                            }
                        }
                        Column {
                            anchors.left: face.right
                            anchors.leftMargin: 16
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 2

                            TitleText {
                                width: parent.width
                                elide: Text.ElideRight
                                text: Library.profileName.length > 0 ? Library.profileName
                                    : Jellyfin.active && Jellyfin.userName.length > 0 ? Jellyfin.userName : qsTr("Account")
                                font.pixelSize: Appearance.fontSize.huge
                                color: Appearance.colors.onPrimaryContainer
                            }
                            StyledText {
                                width: parent.width
                                elide: Text.ElideRight
                                text: !Session.libraryConnected ? qsTr("Not signed in")
                                    : !Session.connected ? qsTr("Playback is not connected")
                                    : Jellyfin.active ? qsTr("Playing from Jellyfin") : qsTr("Playing from Spotify")
                                color: Appearance.colors.onPrimaryContainer
                            }
                        }
                    }
                }

                // listening, looks, and the app itself
                Group { pages: [2, 3] }
                Group { pages: [4, 1, 0] }
                Group { pages: [5, 7] }
            }
            ScrollBar.vertical: StyledScrollBar {}
        }

        Flickable {
            id: scroller
            objectName: "settingsPage"
            anchors.fill: parent
            visible: !root.listing
            contentHeight: pages.height + 32
            boundsBehavior: Flickable.StopAtBounds
            clip: true

            // built behind the list, so that a page is there when tapped
            Loader {
                id: pages
                x: 16
                y: 4
                width: scroller.width - 32
                asynchronous: root.listing
                sourceComponent: SettingsPages {
                    page: root.drawn
                }
            }
            ScrollBar.vertical: StyledScrollBar {}
        }
    }

    // the field being typed in stays clear of the keyboard, which has taken
    // the foot of the page by the time this runs
    Connections {
        target: UiState
        function onKeyboardHeightChanged() {
            if (UiState.keyboardHeight > 0) {
                Qt.callLater(() => {
                    const field = root.Window.activeFocusItem
                    if (!field || root.listing) {
                        return
                    }
                    const top = field.mapToItem(scroller.contentItem, 0, 0).y
                    scroller.contentY = Math.max(0, Math.min(scroller.contentHeight - scroller.height, top - scroller.height / 3))
                })
            }
        }
    }

    TourTip {
        id: tip
        objectName: "settingsTip"
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 12
        width: Math.min(560, root.width - 24)
        place: root.listing ? "settings" : ""
    }
}
