pragma ComponentBehavior: Bound
import QtQuick
import Swift

// the settings themselves (SwiftSettingsView), one page per rail
// destination: what the visualizers and the backdrop cost, the sleep fade and
// audio quality, the folders of music of the person's own, how the app fits
// the desktop, how much it moves and draws, the
// spotify logins, and about. every change applies at once.
Item {
    id: root

    property int page: 0
    /// a phone shows one service's login at a time, the one in use first
    property bool showsJellyfin: Jellyfin.active
    Connections {
        target: Jellyfin
        function onActiveChanged() { root.showsJellyfin = Jellyfin.active }
    }
    readonly property list<string> fades: ["none", "finalSeconds", "entire"]
    readonly property list<int> qualities: [96, 160, 320]
    readonly property list<int> cacheSizes: [500, 1000, 2000]

    component Page: Column {
        width: parent ? parent.width : 0
        spacing: 24
    }

    /// one of the places music can come from: which it is, how its login
    /// stands, and a mark on the one in use
    component SourceRow: RippleButton {
        id: source

        property string symbol
        property string shape
        property string detail
        property bool playing: false
        property bool looking: false

        width: parent ? parent.width : 0
        implicitHeight: 72
        leftPadding: 12
        rightPadding: 12
        buttonRadius: Appearance.rounding.normal
        colBackground: looking ? Appearance.colors.secondaryContainer : "transparent"

        contentItem: Item {
            ShapeIcon {
                id: sourceIcon
                anchors.verticalCenter: parent.verticalCenter
                size: 44
                iconSize: 22
                shape: source.shape
                symbol: source.symbol
                color: source.playing ? Appearance.colors.primary : Appearance.colors.surfaceContainerHighest
                iconColor: source.playing ? Appearance.colors.onPrimary : Appearance.colors.onSurfaceVariant
            }
            Column {
                anchors.left: sourceIcon.right
                anchors.leftMargin: 14
                anchors.right: mark.left
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter

                StyledText {
                    text: source.text
                    font.pixelSize: Appearance.fontSize.normal
                    font.weight: Font.DemiBold
                }
                StyledText {
                    width: parent.width
                    elide: Text.ElideRight
                    text: source.detail
                    font.pixelSize: Appearance.fontSize.smallie
                    color: Appearance.colors.onSurfaceVariant
                }
            }
            MaterialSymbol {
                id: mark
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                text: source.playing ? "radio_button_checked" : "radio_button_unchecked"
                iconSize: 24
                color: source.playing ? Appearance.colors.primary : Appearance.colors.onSurfaceVariant
            }
        }
    }

    /// a login's state: a label, and the state beside a dot that says
    /// whether all is well
    component StatusRow: Item {
        id: status

        property string label
        property string value
        property bool good: false

        width: parent ? parent.width : 0
        height: 40

        StyledText {
            x: 12
            anchors.verticalCenter: parent.verticalCenter
            text: status.label
        }
        Row {
            anchors.right: parent.right
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 8
                height: 8
                radius: 4
                color: status.good ? Appearance.colors.primary : Appearance.colors.error
            }
            StyledText {
                anchors.verticalCenter: parent.verticalCenter
                text: status.value
                color: Appearance.colors.onSurfaceVariant
            }
        }
    }

    implicitHeight: pages.implicitHeight

    // only the chosen page is visible, and a column leaves the rest no room
    Column {
        id: pages
        width: parent.width

        Page {
            visible: root.page === 0

            ContentSection {
                title: qsTr("Visualizer")
                titled: false
                symbol: "graphic_eq"

                ConfigSwitch {
                    text: qsTr("Show audio visualizers")
                    // the spotify app's sound never passes through swift
                    enabled: !SpotifyApp.enabled
                    checked: Settings.visualizersEnabled
                    onToggledTo: (checked) => Settings.visualizersEnabled = checked
                }
                NoteText {
                    visible: SpotifyApp.enabled
                    text: qsTr("Visualizers stay still while Swift plays through the Spotify app.")
                }
                ConfigSwitch {
                    text: qsTr("Player bar visualizer")
                    enabled: Settings.visualizersEnabled
                    checked: Settings.playerBarVisualizer
                    onToggledTo: (checked) => Settings.playerBarVisualizer = checked
                }
                ConfigSwitch {
                    text: qsTr("Track list visualizer")
                    enabled: Settings.visualizersEnabled
                    checked: Settings.trackListVisualizer
                    onToggledTo: (checked) => Settings.trackListVisualizer = checked
                }
                ConfigSwitch {
                    objectName: "immersiveVisualizerSwitch"
                    text: qsTr("Full-screen player visualizer")
                    enabled: Settings.visualizersEnabled
                    checked: Settings.immersiveVisualizer
                    onToggledTo: (checked) => Settings.immersiveVisualizer = checked
                }
                ConfigSelection {
                    text: qsTr("Style")
                    enabled: Settings.visualizersEnabled && Settings.immersiveVisualizer
                    currentIndex: Settings.circularVisualizer ? 1 : 0
                    segments: [
                        Segment { text: qsTr("Normal") },
                        Segment { text: qsTr("Circular") }
                    ]
                    onActivated: (index) => Settings.circularVisualizer = index === 1
                }
                ConfigSelection {
                    text: qsTr("Shape")
                    enabled: Settings.visualizersEnabled && Settings.immersiveVisualizer
                    currentIndex: Settings.visualizerShape === "wave" ? 1 : 0
                    segments: [
                        Segment { text: qsTr("Bars") },
                        Segment { text: qsTr("Wave") }
                    ]
                    onActivated: (index) => Settings.visualizerShape = index === 1 ? "wave" : "bars"
                }
                ConfigSwitch {
                    text: qsTr("Round artwork")
                    // with visualizers on, the circular style rounds the
                    // cover inside its ring
                    enabled: !Settings.visualizersEnabled || !Settings.immersiveVisualizer
                    checked: Settings.roundArtwork || (Settings.visualizersEnabled && Settings.immersiveVisualizer && Settings.circularVisualizer)
                    onToggledTo: (checked) => Settings.roundArtwork = checked
                }
                ConfigSlider {
                    text: qsTr("Sensitivity")
                    enabled: Settings.visualizersEnabled && (Settings.playerBarVisualizer || Settings.trackListVisualizer || Settings.immersiveVisualizer)
                    from: 0.6
                    to: 1.8
                    stepSize: 0.05
                    value: Settings.visualizerSensitivity
                    valueText: Math.round(Settings.visualizerSensitivity * 100) + "%"
                    onMoved: (value) => Settings.visualizerSensitivity = value
                }
                NoteText {
                    text: App.mobile ? qsTr("Turn this off to save battery.") : qsTr("turn this off if u want lower cpu cost")
                }
            }
        }

        Page {
            visible: root.page === 1

            ContentSection {
                title: qsTr("Background")
                titled: false
                symbol: "wallpaper"

                ConfigSwitch {
                    text: qsTr("Live background")
                    checked: Settings.livingBackdrop
                    onToggledTo: (checked) => Settings.livingBackdrop = checked
                }
                ConfigSlider {
                    text: qsTr("Blur")
                    from: 0
                    to: 60
                    stepSize: 1
                    value: Settings.backdropBlur
                    onMoved: (value) => Settings.backdropBlur = value
                }
                ConfigSlider {
                    text: qsTr("Reactivity")
                    enabled: Settings.livingBackdrop
                    from: 0
                    to: 3
                    stepSize: 0.1
                    value: Settings.backdropReactivity
                    valueText: Math.round(Settings.backdropReactivity * 100) + "%"
                    onMoved: (value) => Settings.backdropReactivity = value
                }
                NoteText {
                    text: App.mobile ? qsTr("Turn this off to save battery.") : qsTr("turn this off if u want lower cpu cost")
                }
            }
        }

        Page {
            visible: root.page === 2

            ContentSection {
                title: qsTr("Crossfade")
                symbol: "play_circle"

                ConfigSwitch {
                    text: qsTr("Crossfade between songs")
                    checked: Settings.crossfadeEnabled
                    onToggledTo: (checked) => Settings.crossfadeEnabled = checked
                }
                ConfigSlider {
                    text: qsTr("Crossfade duration")
                    enabled: Settings.crossfadeEnabled
                    from: 1
                    to: 12
                    stepSize: 1
                    value: Settings.crossfadeDurationSeconds
                    valueText: Settings.crossfadeDurationSeconds + qsTr(" s")
                    onMoved: (value) => Settings.crossfadeDurationSeconds = Math.round(value)
                }
            }

            ContentSection {
                title: qsTr("Sleep Timer")
                symbol: "bedtime"

                ConfigSelection {
                    text: qsTr("Fade Out")
                    currentIndex: Math.max(0, root.fades.indexOf(Settings.sleepTimerFade))
                    segments: [
                        Segment { text: qsTr("None") },
                        Segment { text: qsTr("Last 10 Seconds") },
                        Segment { text: qsTr("Whole Timer") }
                    ]
                    onActivated: (index) => Settings.sleepTimerFade = root.fades[index]
                }
                NoteText {
                    text: App.mobile ? qsTr("The music gets quieter before the timer stops it.")
                                     : qsTr("fading lowers the volume as the timer runs down and restores it once playback stops.")
                }
            }

            ContentSection {
                title: qsTr("Audio Quality")
                symbol: "high_quality"

                ConfigSelection {
                    text: qsTr("Streaming")
                    currentIndex: Math.max(0, root.qualities.indexOf(Settings.streamingQuality))
                    segments: [
                        Segment { text: qsTr("96 kbps") },
                        Segment { text: qsTr("160 kbps") },
                        Segment { text: qsTr("320 kbps") }
                    ]
                    onActivated: (index) => Settings.streamingQuality = root.qualities[index]
                }
                ConfigSelection {
                    text: qsTr("Song cache")
                    currentIndex: Math.max(0, root.cacheSizes.indexOf(Settings.songCacheMegabytes))
                    segments: [
                        Segment { text: qsTr("500 MB") },
                        Segment { text: qsTr("1 GB") },
                        Segment { text: qsTr("2 GB") }
                    ]
                    onActivated: (index) => Settings.songCacheMegabytes = root.cacheSizes[index]
                }
                NoteText {
                    text: App.mobile ? qsTr("Both apply the next time playback connects.")
                                     : qsTr("both cache and quality apply the next time playback connects")
                }
            }
        }

        Page {
            visible: root.page === 3

            ContentSection {
                title: qsTr("Local Files")
                symbol: "folder_open"

                MusicPicker {
                    id: musicPicker
                }

                Repeater {
                    model: LocalFiles.sources

                    Item {
                        id: source

                        required property string modelData

                        width: parent ? parent.width : 0
                        height: 48

                        MaterialSymbol {
                            id: sourceSymbol
                            x: 12
                            anchors.verticalCenter: parent.verticalCenter
                            text: source.modelData.match(/\.[A-Za-z0-9]{2,4}$/) ? "audio_file" : "folder"
                            iconSize: 20
                            color: Appearance.colors.onSurfaceVariant
                        }
                        StyledText {
                            anchors.left: sourceSymbol.right
                            anchors.leftMargin: 12
                            anchors.right: removeSource.left
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            text: source.modelData
                            elide: Text.ElideMiddle
                        }
                        IconButton {
                            id: removeSource
                            anchors.right: parent.right
                            anchors.rightMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            symbol: "close"
                            size: 32
                            iconSize: 18
                            tooltip: qsTr("Remove")
                            onClicked: LocalFiles.removeSource(source.modelData)
                        }
                    }
                }

                Flow {
                    x: 8
                    width: parent.width - 16
                    spacing: 8
                    topPadding: LocalFiles.sources.length > 0 ? 4 : 0
                    bottomPadding: 8

                    TextButton {
                        variant: TextButton.Tonal
                        symbol: "create_new_folder"
                        text: qsTr("Add Folder")
                        onClicked: musicPicker.pickFolder()
                    }
                    TextButton {
                        variant: TextButton.Text
                        symbol: "audio_file"
                        text: qsTr("Add Files")
                        onClicked: musicPicker.pickFiles()
                    }
                    TextButton {
                        variant: TextButton.Text
                        symbol: "refresh"
                        text: LocalFiles.scanning ? qsTr("Looking…") : qsTr("Look Again")
                        enabled: LocalFiles.sources.length > 0 && !LocalFiles.scanning
                        onClicked: LocalFiles.rescan()
                    }
                }

                NoteText {
                    text: App.mobile ? qsTr("Titles and covers come from the files' own tags. A .lrc file beside a song gives its lyrics.")
                          : qsTr("each songs title, artists, album and cover come from its own tags, and a .lrc file ")
                          + qsTr("beside a song gives its lyrics. you can also drop files or folders onto the window")
                }
            }

            ContentSection {
                title: qsTr("Lyrics")
                symbol: "lyrics"

                LyricsPicker {
                    id: lyricsPicker
                }

                Item {
                    visible: !App.mobile && Settings.lyricsFolder.length > 0
                    width: parent ? parent.width : 0
                    height: visible ? 48 : 0

                    MaterialSymbol {
                        id: lyricsFolderSymbol
                        x: 12
                        anchors.verticalCenter: parent.verticalCenter
                        text: "folder"
                        iconSize: 20
                        color: Appearance.colors.onSurfaceVariant
                    }
                    StyledText {
                        anchors.left: lyricsFolderSymbol.right
                        anchors.leftMargin: 12
                        anchors.right: clearLyricsFolder.left
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        text: Settings.lyricsFolder
                        elide: Text.ElideMiddle
                    }
                    IconButton {
                        id: clearLyricsFolder
                        anchors.right: parent.right
                        anchors.rightMargin: 4
                        anchors.verticalCenter: parent.verticalCenter
                        symbol: "close"
                        size: 32
                        iconSize: 18
                        tooltip: qsTr("Remove")
                        onClicked: Settings.lyricsFolder = ""
                    }
                }

                Flow {
                    x: 8
                    width: parent.width - 16
                    spacing: 8
                    visible: !App.mobile
                    topPadding: Settings.lyricsFolder.length > 0 ? 4 : 0
                    bottomPadding: 8

                    TextButton {
                        variant: TextButton.Tonal
                        symbol: Settings.lyricsFolder.length > 0 ? "folder_open" : "create_new_folder"
                        text: Settings.lyricsFolder.length > 0 ? qsTr("Change Folder") : qsTr("Choose Folder")
                        onClicked: lyricsPicker.pickFolder()
                    }
                }

                ConfigSwitch {
                    text: qsTr("Word-by-word lyrics from the internet")
                    checked: Settings.onlineWordLyrics
                    onToggledTo: (checked) => Settings.onlineWordLyrics = checked
                }
                NoteText {
                    text: App.mobile ? qsTr("Each word lights up as it is sung. Swift sends the song's title and artist to NetEase to find them.")
                          : qsTr("looks up lyrics where each word lights up as it is sung (from NetEase), sending the song's ")
                          + qsTr("title and artist. a word-by-word .lrc of your own comes first; without either, lines light up whole")
                }

                NoteText {
                    visible: !App.mobile
                    text: qsTr("when spotify has no lyrics for a song, they come from an .lrc file in this folder, ")
                          + qsTr("named \"Artist - Title.lrc\". \"Add Local .lrc File\" in a song's menu copies one in")
                }
            }
        }

        Page {
            visible: root.page === 4

            ContentSection {
                title: qsTr("Language")
                symbol: "language"

                ConfigSelection {
                    text: qsTr("Interface language")
                    objectName: "languageSelection"
                    currentIndex: ["system", "en", "ru"].indexOf(Settings.language)
                    segments: [
                        Segment { text: qsTr("System") },
                        Segment { text: "English" },
                        Segment { text: "Русский" }
                    ]
                    onActivated: (index) => Settings.language = ["system", "en", "ru"][index]
                }
            }

            ContentSection {
                title: qsTr("Colours")
                symbol: "palette"

                ConfigSelection {
                    text: qsTr("Light or dark")
                    // Matugen exports can contain both light and dark variants.
                    currentIndex: Math.max(0, ["system", "light", "dark"].indexOf(Settings.themeMode))
                    segments: [
                        Segment { text: qsTr("System"); symbol: "brightness_auto" },
                        Segment { text: qsTr("Light"); symbol: "light_mode" },
                        Segment { text: qsTr("Dark"); symbol: "dark_mode" }
                    ]
                    onActivated: (index) => Settings.themeMode = ["system", "light", "dark"][index]
                }
                ConfigSwitch {
                    objectName: "playerBarCoverColorsSwitch"
                    text: qsTr("Player bar takes the cover's colours")
                    checked: Settings.playerBarCoverColors
                    onToggledTo: (checked) => Settings.playerBarCoverColors = checked
                }

                Flow {
                    x: 8
                    width: parent.width - 16
                    spacing: 10
                    topPadding: 6
                    bottomPadding: 10

                    Repeater {
                        // a phone has no desktop whose colours to follow
                        model: Theme.themeOptions(Theme.dark).filter(option => !App.mobile || option.id !== "system"
                                                                               || Settings.themeSource === "system")

                        delegate: ThemeSwatch {
                            required property themeOption modelData
                            width: App.mobile ? Math.floor((parent.width - 10) / 2) : implicitWidth
                            option: modelData
                            selected: modelData.id === Settings.themeSource
                            onClicked: Settings.themeSource = modelData.id
                        }
                    }
                }

                Item {
                    width: parent.width
                    height: path.implicitHeight + automatic.implicitHeight + 24
                    visible: Settings.themeSource === "system" && !App.mobile

                    OutlinedTextField {
                        id: path
                        x: 8
                        y: 8
                        width: parent.width - 16
                        placeholder: qsTr("Automatic (optional JSON file path)")
                        text: Settings.matugenColorsPath
                        onAccepted: Settings.matugenColorsPath = text
                    }
                    TextButton {
                        id: automatic
                        x: 8
                        y: path.y + path.height + 8
                        variant: TextButton.Tonal
                        symbol: "refresh"
                        text: qsTr("Auto-detect")
                        onClicked: {
                            path.text = ""
                            Settings.matugenColorsPath = ""
                            Theme.refreshSystemScheme()
                        }
                    }
                    Connections {
                        target: path.inputItem
                        function onActiveFocusChanged() {
                            if (!path.inputItem.activeFocus) {
                                Settings.matugenColorsPath = path.text
                            }
                        }
                    }
                }
                NoteText {
                    visible: !App.mobile
                    text: Settings.themeSource !== "system"
                        ? qsTr("these are hardcoded themes")
                        : (Theme.usingSystemScheme
                            ? qsTr("following ") + Theme.systemSchemePath + qsTr("; updates when the file changes.")
                            : Settings.matugenColorsPath.length > 0
                              ? qsTr("no valid Matugen scheme found at ") + Theme.systemSchemePath
                              : qsTr("automatically looks for Matugen JSON in common config and cache folders. an optional path overrides discovery."))
                }
            }

            ContentSection {
                // a mac window keeps its traffic lights, and has no tray
                visible: !App.macOS && !App.mobile
                title: qsTr("Window")
                symbol: "web_asset"

                ConfigSelection {
                    objectName: "windowControlsMode"
                    visible: App.windows
                    text: qsTr("Window controls")
                    currentIndex: Settings.nativeTitleBar ? 0 : 1
                    segments: [
                        Segment { text: qsTr("Native title bar") },
                        Segment { text: qsTr("In-app") }
                    ]
                    onActivated: (index) => Settings.nativeTitleBar = index === 0
                }
                ConfigSwitch {
                    text: qsTr("Window buttons")
                    visible: !App.windows
                    checked: Settings.showWindowControls
                    onToggledTo: (checked) => Settings.showWindowControls = checked
                }
                ConfigSwitch {
                    objectName: "windowControlsOnRightSwitch"
                    text: App.windows ? qsTr("Window controls on right") : qsTr("Window buttons on right")
                    checked: Settings.windowControlsOnRight
                    enabled: App.windows ? !Settings.nativeTitleBar : Settings.showWindowControls
                    onToggledTo: (checked) => Settings.windowControlsOnRight = checked
                }
                ConfigSwitch {
                    text: App.windows ? qsTr("Always show tray icon") : qsTr("Tray icon")
                    checked: Settings.trayIcon
                    onToggledTo: (checked) => Settings.trayIcon = checked
                }
                NoteText {
                    text: App.windows
                        ? qsTr("closing the window keeps Swift running in the tray. choose Quit Swift from the tray menu to exit.")
                        : qsTr("window buttons are for desktops that draw none of their own, Hyprland closes and moves windows itself")
                }
            }
        }

        Page {
            visible: root.page === 5

            ContentSection {
                title: qsTr("Motion")
                symbol: "animation"

                ConfigSwitch {
                    text: qsTr("Reduce motion")
                    checked: Settings.reduceMotion || Settings.performanceMode
                    enabled: !Settings.performanceMode
                    onToggledTo: (checked) => Settings.reduceMotion = checked
                }
                ConfigSwitch {
                    text: qsTr("Performance mode")
                    checked: Settings.performanceMode
                    onToggledTo: (checked) => Settings.performanceMode = checked
                }
                NoteText {
                    text: App.mobile ? qsTr("Reduce motion stops what moves by itself. Performance mode turns off every animation and saves the most battery.")
                        : qsTr("reduced motion stops anything from constantly animating on its own, interactions still animate tho. ")
                        + qsTr("performance mode goes way further, NOTHING animates! drastically improves performance but looks ugly imo")
                }
            }

            ContentSection {
                title: qsTr("Shapes")
                symbol: "category"

                ConfigSwitch {
                    text: qsTr("No shapes")
                    checked: Settings.noShapes
                    onToggledTo: (checked) => Settings.noShapes = checked
                }
                NoteText {
                    text: App.mobile ? qsTr("Hides the coloured shapes behind pages and icons.") : qsTr("less shapes if you prefer minimalistic look")
                }
            }
        }

        // the logins: who is signed in, the library's and playback's state,
        // connecting them again, and logging out
        Page {
            visible: root.page === 6


            ContentSection {
                visible: !App.mobile
                title: "Discord Rich Presence"
                symbol: "share"

                ConfigSwitch {
                    text: qsTr("Share listening activity")
                    checked: Settings.discordEnabled
                    onToggledTo: (checked) => Settings.discordEnabled = checked
                }
                // hiding it: the connection stays, Discord just shows nothing.
                // a click hides it until clicked again; holding steps through
                // timed hides and letting go takes the one showing
                Item {
                    width: parent.width
                    height: 56
                    visible: Settings.discordEnabled

                    StyledText {
                        anchors.left: parent.left
                        anchors.leftMargin: 12
                        anchors.right: discordHide.left
                        anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Activity on Discord")
                        elide: Text.ElideRight
                    }
                    TextButton {
                        id: discordHide
                        objectName: "discordHide"

                        readonly property var durations: [
                            { minutes: 15, label: qsTr("Hide for 15 min") },
                            { minutes: 30, label: qsTr("Hide for 30 min") },
                            { minutes: 60, label: qsTr("Hide for 1 hour") },
                            { minutes: 120, label: qsTr("Hide for 2 hours") }
                        ]
                        property int holdSteps: 0
                        // the button never narrows mid-hold, so a shorter label
                        // can't slide it out from under the pointer
                        property real holdWidth: 0
                        readonly property var held: holdSteps > 0 ? durations[(holdSteps - 1) % durations.length] : null
                        readonly property bool showsHidden: Discord.hidden && !held

                        function endHold() {
                            holdSteps = 0
                            holdWidth = 0
                        }

                        anchors.right: parent.right
                        anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        implicitWidth: Math.max(naturalWidth, holdWidth)
                        text: held ? held.label
                            : !Discord.hidden ? qsTr("Hide activity")
                            : Discord.hiddenUntil.getTime()
                                ? qsTr("Hidden until %1 · Show again").arg(Qt.formatTime(Discord.hiddenUntil, "hh:mm"))
                                : qsTr("Hidden · Show again")
                        symbol: showsHidden ? "visibility" : "visibility_off"
                        variant: showsHidden ? TextButton.Filled : TextButton.Tonal
                        tooltip: qsTr("Hold to pick how long")

                        onPressed: holdWidth = width
                        onCanceled: endHold()
                        onClicked: {
                            if (held) Discord.hideFor(held.minutes)
                            else if (Discord.hidden) Discord.show()
                            else Discord.hideFor(0)
                            endHold()
                        }

                        Timer {
                            interval: 700
                            repeat: true
                            running: discordHide.down
                            onTriggered: {
                                discordHide.holdWidth = Math.max(discordHide.holdWidth, discordHide.width)
                                discordHide.holdSteps++
                            }
                        }

                        // each step pops the button a little. a transform of
                        // its own: `scale` is busy holding the press squish
                        readonly property bool popping: holdPop.running
                        transform: Scale {
                            id: holdPopScale
                            origin.x: discordHide.width / 2
                            origin.y: discordHide.height / 2
                        }
                        onHoldStepsChanged: {
                            if (holdSteps <= 0) return
                            if (!Appearance.performanceMode) holdPop.restart()
                        }

                        SequentialAnimation {
                            id: holdPop
                            ParallelAnimation {
                                NumberAnimation { target: holdPopScale; property: "xScale"; to: 1.07; duration: 80; easing.type: Easing.OutCubic }
                                NumberAnimation { target: holdPopScale; property: "yScale"; to: 1.07; duration: 80; easing.type: Easing.OutCubic }
                            }
                            ParallelAnimation {
                                NumberAnimation { target: holdPopScale; property: "xScale"; to: 1; duration: 320; easing.type: Easing.OutBack; easing.overshoot: 2.2 }
                                NumberAnimation { target: holdPopScale; property: "yScale"; to: 1; duration: 320; easing.type: Easing.OutBack; easing.overshoot: 2.2 }
                            }
                        }
                    }
                }
                OutlinedTextField {
                    id: discordId
                    x: 8
                    width: Math.min(460, parent.width - 16)
                    placeholder: qsTr("Discord Application ID")
                    text: Settings.discordApplicationId
                    onAccepted: Settings.discordApplicationId = text
                    Connections {
                        target: discordId.inputItem
                        function onActiveFocusChanged() {
                            if (!discordId.inputItem.activeFocus) Settings.discordApplicationId = discordId.text
                        }
                    }
                }
                NoteText {
                    text: discordId.text.length > 0 && !/^[0-9]{17,20}$/.test(discordId.text.trim())
                        ? qsTr("Enter a valid numeric Application ID (17–20 digits).")
                        : !Settings.discordEnabled ? qsTr("Listening activity is private. Enable to share track, artist and progress with Discord.")
                        : Settings.discordApplicationId.length === 0 ? qsTr("Create an application in the Discord Developer Portal and paste its Application ID above. No token or secret is needed.")
                        : Discord.status
                }
                TextButton {
                    x: 8
                    text: qsTr("Open Discord Developer Portal")
                    variant: TextButton.Text
                    onClicked: Qt.openUrlExternally("https://discord.com/developers/applications")
                }
            }

            ContentSection {
                title: qsTr("Music Source")
                symbol: "library_music"

                SourceRow {
                    objectName: "sourceSpotify"
                    visible: App.mobile
                    symbol: "graphic_eq"
                    shape: "sunny"
                    text: "Spotify"
                    detail: Session.spotifyLibraryConnected && Session.spotifyConnected ? qsTr("Connected")
                        : Session.spotifyLibraryConnected ? qsTr("Playback is missing")
                        : Session.spotifyConnected ? qsTr("Library is missing") : qsTr("Not signed in")
                    playing: !Jellyfin.active
                    looking: !root.showsJellyfin
                    onClicked: {
                        root.showsJellyfin = false
                        Jellyfin.active = false
                    }
                }
                SourceRow {
                    objectName: "sourceJellyfin"
                    visible: App.mobile
                    symbol: "dns"
                    shape: "clover4"
                    text: "Jellyfin"
                    detail: Jellyfin.connected ? Jellyfin.userName : qsTr("Not signed in")
                    playing: Jellyfin.active
                    looking: root.showsJellyfin
                    onClicked: {
                        root.showsJellyfin = true
                        if (Jellyfin.connected) {
                            Jellyfin.active = true
                        }
                    }
                }
                ConfigSelection {
                    visible: !App.mobile
                    objectName: "musicSource"
                    text: qsTr("Play music from")
                    currentIndex: Jellyfin.active ? 1 : 0
                    segments: [
                        Segment { text: "Spotify" },
                        Segment { text: "Jellyfin"; enabled: Jellyfin.connected }
                    ]
                    onActivated: (index) => Jellyfin.active = index === 1
                }
                NoteText {
                    text: App.mobile ? qsTr("The whole app shows the one you pick. Both logins stay, and switching stops the music.")
                          : qsTr("home, search, playlists and favourites show the one you pick. both logins are kept, and switching stops what is playing.")
                }
            }

            ContentSection {
                visible: !App.mobile || root.showsJellyfin
                title: "Jellyfin"
                symbol: "dns"

                StatusRow {
                    label: qsTr("Status")
                    value: qsTranslate("Jellyfin", Jellyfin.status)
                    good: Jellyfin.connected && Jellyfin.status === "Connected"
                }
                Item {
                    width: parent.width
                    height: 56
                    visible: Jellyfin.connected

                    Column {
                        x: 12
                        width: parent.width - 24
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 2

                        StyledText {
                            width: parent.width
                            text: Jellyfin.userName
                            elide: Text.ElideRight
                            font.pixelSize: Appearance.fontSize.larger
                            font.weight: Font.DemiBold
                        }
                        StyledText {
                            width: parent.width
                            text: Jellyfin.server
                            elide: Text.ElideMiddle
                            color: Appearance.colors.onSurfaceVariant
                        }
                    }
                }
                Flow {
                    x: 8
                    width: parent.width - 16
                    spacing: 8
                    visible: Jellyfin.connected

                    TextButton {
                        symbol: "logout"
                        text: qsTr("Sign Out of Jellyfin")
                        variant: App.mobile ? TextButton.Outlined : TextButton.Filled
                        colBackground: App.mobile ? "transparent" : Appearance.colors.error
                        colBackgroundHover: App.mobile ? Qt.alpha(Appearance.colors.error, 0.08) : Appearance.colors.errorHover
                        labelColor: App.mobile ? Appearance.colors.error : Appearance.colors.onError
                        onClicked: Jellyfin.signOut()
                    }
                }
                JellyfinLogin {
                    x: 8
                    width: Math.min(460, parent.width - 16)
                    topPadding: 4
                    visible: !Jellyfin.connected
                }
                NoteText {
                    text: App.mobile ? qsTr("Swift never keeps your password, only a token from your server.")
                          : qsTr("your own server's songs, playlists and favourites. the password is sent once to sign in and never kept, only the token the server gives back.")
                }
            }

            ContentSection {
                visible: !App.mobile || !root.showsJellyfin
                title: qsTr("Spotify Account")
                symbol: "account_circle"

                Item {
                    width: parent.width
                    height: 72

                    Item {
                        id: avatar
                        x: 12
                        anchors.verticalCenter: parent.verticalCenter
                        width: 48
                        height: 48

                        // the profile on show is the source's, and this card is spotify's
                        ArtworkImage {
                            anchors.fill: parent
                            Reveal.shown: !Jellyfin.active && Library.profileArtworkUrl.toString().length > 0
                            circular: true
                            source: Jellyfin.active ? "" : Library.profileArtworkUrl
                            placeholderSymbol: "person"
                        }
                        MaterialSymbol {
                            anchors.centerIn: parent
                            Reveal.shown: Jellyfin.active || Library.profileArtworkUrl.toString().length === 0
                            text: "account_circle"
                            iconSize: 48
                            fill: 1
                            color: Appearance.colors.onSurfaceVariant
                        }
                    }

                    Column {
                        anchors.left: avatar.right
                        anchors.leftMargin: 18
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 2

                        StyledText {
                            width: parent.width
                            text: !Jellyfin.active && Library.profileName.length > 0 ? Library.profileName : "Spotify"
                            elide: Text.ElideRight
                            font.pixelSize: Appearance.fontSize.larger
                            font.weight: Font.DemiBold
                        }
                        StyledText {
                            width: parent.width
                            text: Session.spotifyLibraryConnected && Session.spotifyConnected ? qsTr("Library and playback connected")
                                : Session.spotifyLibraryConnected ? qsTr("Library connected")
                                : Session.spotifyConnected ? qsTr("Playback connected") : qsTr("Not signed in")
                            elide: Text.ElideRight
                            color: Appearance.colors.onSurfaceVariant
                        }
                    }
                }

                Flow {
                    x: 8
                    width: parent.width - 16
                    spacing: 8

                    TextButton {
                        symbol: "logout"
                        text: qsTr("Log Out")
                        variant: App.mobile ? TextButton.Outlined : TextButton.Filled
                        colBackground: App.mobile ? "transparent" : Appearance.colors.error
                        colBackgroundHover: App.mobile ? Qt.alpha(Appearance.colors.error, 0.08) : Appearance.colors.errorHover
                        labelColor: App.mobile ? Appearance.colors.error : Appearance.colors.onError
                        enabled: Session.spotifyLibraryConnected || Session.spotifyConnected
                        visible: !App.mobile || enabled
                        onClicked: logOutDialog.open()
                    }
                }
                NoteText {
                    visible: !App.mobile
                    text: qsTr("forgets both logins on this computer, local files stay of course")
                }

                StyledDialog {
                    id: logOutDialog
                    headline: qsTr("Log Out of Spotify?")
                    symbol: "logout"
                    iconShape: "ghostish"
                    body: App.mobile ? qsTr("Swift forgets both Spotify logins on this phone. You can connect again any time.")
                          : qsTr("swift forgets your library and playback logins on this computer. you can connect again any time.")

                    buttons: [
                        TextButton {
                            text: qsTr("Log Out")
                            colBackground: Appearance.colors.error
                            colBackgroundHover: Appearance.colors.errorHover
                            labelColor: Appearance.colors.onError
                            onClicked: {
                                Session.logOut()
                                logOutDialog.accept()
                            }
                        },
                        TextButton {
                            variant: TextButton.Text
                            text: qsTr("Cancel")
                            onClicked: logOutDialog.close()
                        }
                    ]
                }
            }

            ContentSection {
                visible: !App.mobile || !root.showsJellyfin
                title: qsTr("Spotify Library")
                symbol: "library_music"

                StatusRow {
                    label: qsTr("Status")
                    value: qsTranslate("SpotifySession", Session.libraryStatus)
                    good: Session.spotifyLibraryConnected && !Session.libraryNeedsAuthorizationUpgrade
                }
                OutlinedTextField {
                    x: 8
                    width: Math.min(460, parent.width - 16)
                    placeholder: qsTr("Spotify Client ID")
                    text: Session.libraryClientId
                    onTextEdited: Session.libraryClientId = text
                }
                Flow {
                    x: 8
                    width: parent.width - 16
                    spacing: 8
                    topPadding: 4

                    TextButton {
                        variant: TextButton.Tonal
                        symbol: "library_music"
                        text: Session.spotifyLibraryConnected ? qsTr("Reconnect Library") : qsTr("Connect Library")
                        enabled: Session.libraryClientId.trim().length > 0 && !Session.loginInProgress
                        onClicked: Session.beginLibraryLogin()
                    }
                }
                NoteText {
                    text: Session.libraryNeedsAuthorizationUpgrade
                          ? qsTr("reconnect once to let Swift edit playlists and save songs")
                          : App.mobile ? qsTr("Playlists, favourites and search come through your own Spotify app.")
                          : qsTr("your playlists, saved songs and search come through the Spotify app whose Client ID is above.")
                }
            }

            ContentSection {
                visible: !App.mobile || !root.showsJellyfin
                title: qsTr("Spotify Playback")
                symbol: "play_circle"

                StatusRow {
                    label: qsTr("Status")
                    value: Session.spotifyConnected ? qsTr("Connected") : qsTr("Not connected")
                    good: Session.spotifyConnected
                }
                Flow {
                    x: 8
                    width: parent.width - 16
                    spacing: 8
                    topPadding: 4

                    TextButton {
                        variant: TextButton.Tonal
                        symbol: "play_circle"
                        text: Session.spotifyConnected ? qsTr("Reconnect Playback") : qsTr("Connect Playback")
                        enabled: !Session.loginInProgress
                        onClicked: Session.beginPlaybackLogin()
                    }
                }
                NoteText {
                    text: App.mobile ? qsTr("Playing needs a second login with a Premium account.")
                                     : qsTr("playing music needs a Spotify Premium login of its own, separate from the librarys")
                }
            }
        }

        Page {
            visible: root.page === 7

            ContentSection {
                visible: App.mobile
                title: qsTr("Updates")
                symbol: "system_update"

                NoteText {
                    objectName: "updateStatus"
                    text: Updater.state === Updater.Checking ? qsTr("Looking for a newer version…")
                        : Updater.state === Updater.Downloading ? qsTr("Downloading… %1%").arg(Math.round(Updater.progress * 100))
                        : Updater.state === Updater.Installing ? qsTr("Android asks before it installs. Swift closes for that, so open it again afterwards.")
                        : Updater.failure === Updater.CheckFailed ? qsTr("Could not look for updates. Check your connection and try again.")
                        : Updater.failure === Updater.DownloadFailed ? qsTr("The download did not arrive. Check your connection and try again.")
                        : Updater.failure === Updater.InstallFailed ? qsTr("Android could not install it. Check that there is enough free space and try again.")
                        : Updater.version.length > 0 ? qsTr("Swift %1 is here").arg(Updater.version)
                        : isNaN(Updater.checkedAt.getTime()) ? qsTr("Swift looks for updates every two hours while it is open.")
                        : qsTr("This is the newest version. Last checked at %1.").arg(Qt.formatTime(Updater.checkedAt, "hh:mm"))
                }
                Flow {
                    x: 8
                    width: parent.width - 16
                    topPadding: 4
                    bottomPadding: 8

                    TextButton {
                        objectName: "updateButton"
                        variant: Updater.version.length > 0 ? TextButton.Filled : TextButton.Tonal
                        symbol: Updater.version.length > 0 ? "download" : "refresh"
                        text: Updater.version.length > 0 ? qsTr("Update") : qsTr("Check for Updates")
                        enabled: Updater.state === Updater.Idle || Updater.state === Updater.Available
                        onClicked: Updater.version.length > 0 ? Updater.install() : Updater.check()
                    }
                }
                ConfigSwitch {
                    objectName: "betaSwitch"
                    text: qsTr("Beta versions")
                    checked: Updater.beta
                    onToggledTo: (checked) => Updater.beta = checked
                }
                NoteText {
                    text: Updater.beta ? qsTr("You get test versions with new features first. They can have bugs. Switch off to get only finished versions again; a test version stays until a finished one is newer.")
                                       : qsTr("Switch on to try new features first, in test versions that can still have bugs.")
                }
            }

            ContentSection {
                visible: App.mobile
                title: qsTr("Tips")
                symbol: "lightbulb"

                ConfigSwitch {
                    objectName: "tipsSwitch"
                    text: qsTr("Explain new parts as I open them")
                    checked: Settings.tipsEnabled
                    onToggledTo: (checked) => Settings.tipsEnabled = checked
                }
                Flow {
                    x: 8
                    width: parent.width - 16
                    topPadding: 4
                    bottomPadding: 8

                    TextButton {
                        objectName: "tipsAgain"
                        variant: TextButton.Tonal
                        symbol: "replay"
                        text: qsTr("Show All Tips Again")
                        enabled: Settings.seenTips.length > 0
                        onClicked: Tour.restart()
                    }
                }
            }

            ContentSection {
                // a recording stays findable, so it can be sent
                visible: !App.mobile || about.revealed || Settings.debuggingEnabled || LogRecorder.recording
                         || SpotifyApp.enabled
                title: qsTr("Debugging")
                symbol: "bug_report"

                ConfigSwitch {
                    objectName: "recordLog"
                    text: qsTr("Record a log")
                    checked: LogRecorder.recording
                    onToggledTo: (checked) => LogRecorder.recording = checked
                }
                NoteText {
                    text: qsTr("Records everything the app does, also after a restart, until it's turned off. Passwords and keys are left out. Turn it on, do what goes wrong, then send the log.")
                }
                Flow {
                    x: 8
                    width: parent.width - 16
                    spacing: 8
                    topPadding: 4

                    TextButton {
                        objectName: "sendLog"
                        variant: TextButton.Tonal
                        symbol: "share"
                        text: LogRecorder.size > 0
                              ? qsTr("Send Log (%1 KB)").arg(Math.max(1, Math.round(LogRecorder.size / 1024)))
                              : qsTr("Send Log")
                        enabled: LogRecorder.size > 0
                        onClicked: LogRecorder.share()
                    }
                    TextButton {
                        variant: TextButton.Tonal
                        symbol: "delete"
                        text: qsTr("Delete Log")
                        enabled: LogRecorder.size > 0
                        onClicked: LogRecorder.clear()
                    }
                }

                ConfigSwitch {
                    objectName: "playThroughSpotifyApp"
                    visible: SpotifyApp.available
                    text: qsTr("Play through the Spotify app")
                    checked: SpotifyApp.enabled
                    onToggledTo: (checked) => SpotifyApp.enabled = checked
                }
                NoteText {
                    visible: SpotifyApp.available
                    text: qsTr("For accounts Spotify gives Swift no keys for (\"error audio key 0 1\"): the Spotify app plays the songs, Swift picks them. Needs Spotify Premium and the Spotify app. The equalizer, the visualizers, tempo and pitch, the TV and the Wi-Fi jam's sound do not work this way.")
                }
                NoteText {
                    visible: SpotifyApp.available && SpotifyApp.enabled
                    text: qsTr("Once, in your app on developer.spotify.com: Settings, Edit, tick \"Android\" under the APIs used, add this package name and fingerprint exactly as they are here, capital letters included, and save. If the Spotify app is signed in to another account than yours there, add that account under User Management too.")
                         + "\n" + SpotifyApp.packageName + "\n" + SpotifyApp.fingerprint
                }
                Flow {
                    visible: SpotifyApp.available && SpotifyApp.enabled
                    x: 8
                    width: parent.width - 16
                    spacing: 8
                    topPadding: 4

                    TextButton {
                        variant: TextButton.Tonal
                        symbol: "content_copy"
                        text: qsTr("Copy package name")
                        onClicked: App.copyToClipboard(SpotifyApp.packageName)
                    }
                    TextButton {
                        variant: TextButton.Tonal
                        symbol: "content_copy"
                        text: qsTr("Copy fingerprint")
                        onClicked: App.copyToClipboard(SpotifyApp.fingerprint)
                    }
                }
                NoteText {
                    visible: SpotifyApp.available && SpotifyApp.enabled
                    text: !SpotifyApp.installed ? qsTr("The Spotify app is not installed.")
                        : SpotifyApp.connected ? qsTr("Connected to the Spotify app.")
                        : SpotifyApp.problem.length > 0 ? qsTr("The Spotify app said: %1").arg(SpotifyApp.problem)
                        : qsTr("Connects to the Spotify app when a song plays.")
                }

                ConfigSwitch {
                    text: qsTr("Debugging shortcuts")
                    checked: Settings.debuggingEnabled
                    onToggledTo: (checked) => Settings.debuggingEnabled = checked
                }
                NoteText {
                    text: qsTr("Adds a seconds dial to the sleep timer, so a fade can be watched without waiting out a long ass timer")
                }

                Flow {
                    x: 8
                    width: parent.width - 16
                    spacing: 8
                    topPadding: 4

                    TextButton {
                        variant: TextButton.Tonal
                        symbol: "hourglass_empty"
                        text: qsTr("Play Loading Test")
                        onClicked: Player.playLoadingTest()
                    }
                }
                NoteText {
                    text: qsTr("plays a song that never finishes loading, so the visualizers loading animation can be watched")
                }
            }

            ContentSection {
                id: about

                property bool revealed: false

                title: qsTr("About")
                titled: false
                symbol: "info"

                Row {
                    x: 12
                    width: parent.width - 24
                    topPadding: 8
                    bottomPadding: 8
                    spacing: 16

                    // the app's icon
                    Item {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 72
                        height: 72

                        Image {
                            anchors.centerIn: parent
                            width: 46
                            height: 46
                            source: "qrc:/qt/qml/Swift/resources/swift-icon.png"
                            sourceSize: Qt.size(96, 96)
                            smooth: true
                            mipmap: true
                        }
                    }

                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 2

                        StyledText {
                            text: "Swift " + App.version
                            font.weight: Font.Medium

                            TapHandler {
                                onTapped: about.revealed = true
                            }
                            HoverHandler {
                                cursorShape: Qt.PointingHandCursor
                            }
                        }
                        StyledText {
                            width: Math.min(implicitWidth, about.width - 24 - 72 - 16 - 16)
                            wrapMode: Text.Wrap
                            text: qsTr("developed by quentino, the biggest genius on earth")
                            font.pixelSize: Appearance.fontSize.smaller
                            color: Appearance.colors.onSurfaceVariant
                        }
                        StyledText {
                            topPadding: 8
                            visible: opacity > 0
                            opacity: about.revealed ? 1 : 0
                            scale: about.revealed ? 1 : 0.92
                            transformOrigin: Item.Left
                            text: qsTr("no secret dev options here...")
                            font.weight: Font.DemiBold
                            color: Appearance.colors.primary

                            Behavior on opacity {
                                NumberAnimation { duration: Appearance.duration(250); easing.type: Easing.OutCubic }
                            }
                            Behavior on scale {
                                ElementMoveSmall {}
                            }
                        }
                    }
                }
            }
        }
    }
}
