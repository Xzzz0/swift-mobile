pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Dialogs
import Swift

// the system's own pickers for music to add to Local Files: a folder,
// searched all the way down, or a few files. given a playlist made here,
// what is picked is copied into it instead
Item {
    id: root

    property string playlistId

    /// the phone is being asked whether its music may be read; a folder there
    /// is read where it is, which it has to allow first
    property bool asking: false

    function pickFolder() {
        if (App.mobile) {
            asking = true
            App.requestMusicAccess()
        } else {
            folderDialog.open()
        }
    }

    Connections {
        target: App
        enabled: root.asking
        function onMusicAccessAnswered(granted: bool) {
            root.asking = false
            if (granted) {
                folderDialog.open()
            } else {
                UiState.toastRequested(qsTr("Swift may not read the music on this phone"))
            }
        }
    }

    function pickFiles() {
        fileDialog.open()
    }

    function add(urls: list<url>) {
        if (playlistId.length > 0) {
            LocalFiles.addFiles(playlistId, urls)
            UiState.toastRequested(qsTr("Adding to the playlist…"))
            return
        }
        const added = LocalFiles.addSources(urls)
        UiState.toastRequested(added > 0 ? qsTr("Looking for music…") : qsTr("Already in Local Files"))
    }

    FolderDialog {
        id: folderDialog
        title: qsTr("Add a Folder of Music")
        onAccepted: root.add([selectedFolder])
    }

    FileDialog {
        id: fileDialog
        title: root.playlistId.length > 0 ? qsTr("Add Tracks") : qsTr("Add Music Files")
        fileMode: FileDialog.OpenFiles
        nameFilters: ["Music (*.mp3 *.flac *.ogg *.oga *.m4a *.mp4 *.aac *.wav *.aif *.aiff)"]
        onAccepted: root.add(selectedFiles)
    }
}
