pragma ComponentBehavior: Bound
import QtQuick
import Swift

StyledDialog {
    id: root

    property playlist playlist

    function ask(target: playlist) {
        playlist = target
        open()
    }

    headline: qsTr("Delete “%1”?").arg(playlist.name)
symbol: "delete"
iconShape: "ghostish"
    body: playlist.isLocal ? qsTr("This deletes the playlist from this computer. Its music files stay where they are.")
                           : Jellyfin.active ? qsTr("This deletes the playlist on your Jellyfin server.")
                           : qsTr("This removes the playlist from your Spotify library.")

    buttons: [
        TextButton {
            text: qsTr("Delete Playlist")
            colBackground: Appearance.colors.error
            colBackgroundHover: Appearance.colors.errorHover
            labelColor: Appearance.colors.onError
            onClicked: {
                Library.deletePlaylist(root.playlist)
                root.accept()
            }
        },
        TextButton {
            variant: TextButton.Text
            text: qsTr("Cancel")
            onClicked: root.close()
        }
    ]
}
