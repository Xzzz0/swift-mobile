pragma Singleton
pragma ComponentBehavior: Bound
import QtQuick
import Swift

// the phone's tour: no round to sit through, but a word on each part of the
// app the first time it is opened (TourTip shows it). what has been read is
// kept in the settings.
QtObject {
    id: root

    readonly property bool enabled: App.mobile && Settings.tipsEnabled

    readonly property var tips: ({
        "home": {
            symbol: "home",
            shape: "sunny", title: qsTr("This is your home"),
            body: qsTr("What you played last waits on top, your playlists and artists below. Slide along the bar at the bottom to get around.") },
        "search": {
            symbol: "search",
            shape: "cookie9", title: qsTr("Find anything"),
            body: qsTr("Songs, albums, artists and playlists show up as you type. Hold a song to queue it or add it to a playlist.") },
        "songs": {
            symbol: "star",
            shape: "flower", title: qsTr("Your favourites"),
            body: qsTr("Every song you tap the star on ends up here.") },
        "playlists": {
            symbol: "library_music",
            shape: "clover4", title: qsTr("All your playlists"),
            body: qsTr("The first tile makes a new one. Hold a playlist to pin it, so it shows on Home.") },
        "playlist": {
            symbol: "queue_music",
            shape: "cookie6", title: qsTr("Inside a playlist"),
            body: qsTr("Sort and edit it with the buttons at the top. Hold a song for everything you can do with it.") },
        "album": {
            symbol: "album",
            shape: "cookie12", title: qsTr("An album"),
            body: qsTr("Play it from the start, or tap any song to begin there.") },
        "artist": {
            symbol: "person",
            shape: "heart", title: qsTr("An artist's page"),
            body: qsTr("Their top songs come first, albums and singles follow below.") },
        "local": {
            symbol: "folder_open",
            shape: "puffy", title: qsTr("Music on this phone"),
            body: qsTr("Add a folder once and Swift keeps its songs here. They play without internet or an account.") },
        "player": {
            symbol: "play_circle",
            shape: "sunny", title: qsTr("The big player"),
            body: qsTr("The icons at the top switch between cover, lyrics, queue, sleep timer and sound. The arrow takes you back.") },
        "player.lyrics": {
            symbol: "lyrics",
            shape: "cookie9", title: qsTr("Sing along"),
            body: qsTr("Tap a line to jump right to it.") },
        "player.queue": {
            symbol: "queue_music",
            shape: "cookie6", title: qsTr("Playing next"),
            body: qsTr("Everything coming up, in order. Tap a song to skip to it.") },
        "player.jam": {
            symbol: "groups",
            shape: "clover4", title: qsTr("Listen together"),
            body: qsTr("Start a jam and send the link to friends. Everyone adds songs to the same queue.") },
        "player.sleep": {
            symbol: "bedtime",
            shape: "puffy", title: qsTr("Fall asleep to music"),
            body: qsTr("Pick a time and Swift stops by itself, with a soft fade if you like.") },
        "player.audio": {
            symbol: "tune",
            shape: "gem", title: qsTr("Shape the sound"),
            body: qsTr("Equalizer, crossfade and speed live here. Save your own mix as a preset.") },
        "player.pitch": {
            symbol: "piano",
            shape: "flower", title: qsTr("Change the key"),
            body: qsTr("Move the song up or down until it fits your voice. The speed stays the same.") },
        "settings": {
            symbol: "settings",
            shape: "cookie9", title: qsTr("Make Swift yours"),
            body: qsTr("Each row shows what is set right now. Tap one to change it.") }
    })

    function unread(place: string): bool {
        return enabled && tips[place] !== undefined && Settings.seenTips.indexOf(place) < 0
    }

    function markRead(place: string) {
        if (Settings.seenTips.indexOf(place) < 0) {
            Settings.seenTips = Settings.seenTips.concat([place])
        }
    }

    function restart() {
        Settings.seenTips = []
        Settings.tipsEnabled = true
    }
}
