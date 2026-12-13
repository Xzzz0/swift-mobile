pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Dialogs
import Swift

// the system's own pickers for lyrics of the person's own: the folder they
// are all kept in, and an .lrc for a song spotify has none for, copied into
// it. with no folder chosen yet, the folder is asked for first
Item {
    id: root

    property song pending
    property bool adding: false

    function pickFolder() {
        adding = false
        folderDialog.open()
    }

    function pickFor(target: song) {
        pending = target
        adding = true
        if (Settings.lyricsFolder.length === 0) {
            folderDialog.open()
        } else {
            fileDialog.open()
        }
    }

    FolderDialog {
        id: folderDialog
        title: qsTr("Choose a Folder for Lyrics")
        onAccepted: {
            Settings.lyricsFolder = selectedFolder.toString()
            if (root.adding) {
                fileDialog.open()
            }
        }
        onRejected: root.adding = false
    }

    FileDialog {
        id: fileDialog
        title: qsTr("Add Local .lrc File")
        nameFilters: ["Lyrics (*.lrc *.LRC)"]
        onAccepted: {
            root.adding = false
            UiState.toastRequested(Player.addLyricsFile(root.pending, selectedFile)
                ? qsTr("Lyrics added")
                : qsTr("No lyrics in that file"))
        }
        onRejected: root.adding = false
    }
}
