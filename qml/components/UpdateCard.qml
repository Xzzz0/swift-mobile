import QtQuick
import Swift

// a newer version is out: what it is, and the button that fetches it.
HintCard {
    id: root

    /// the version put off, until the next start
    property string putOff
    /// the page it belongs on shows
    property bool wanted: true
    readonly property bool offered: Updater.version.length > 0 && putOff !== Updater.version

    open: wanted && offered
    visible: opacity > 0
    opacity: open ? 1 : 0
    shape: "softBurst"
    symbol: "system_update"
    title: qsTr("Swift %1 is here").arg(Updater.version)
    body: Updater.state === Updater.Downloading ? qsTr("Downloading… %1%").arg(Math.round(Updater.progress * 100))
        : Updater.state === Updater.Installing ? qsTr("Android asks before it installs. Swift closes for that, so open it again afterwards.")
        : Updater.failure === Updater.DownloadFailed ? qsTr("The download did not arrive. Check your connection and try again.")
        : Updater.failure === Updater.InstallFailed ? qsTr("Android could not install it. Check that there is enough free space and try again.")
        : qsTr("The music stops while it installs. Your logins and settings stay.")

    Behavior on opacity {
        NumberAnimation { duration: Appearance.duration(200); easing.type: Easing.OutCubic }
    }

    TextButton {
        objectName: "updateLater"
        variant: TextButton.Text
        labelColor: root.scheme.onPrimaryContainer
        text: qsTr("Later")
        onClicked: root.putOff = Updater.version
    }
    TextButton {
        objectName: "updateNow"
        text: qsTr("Update")
        enabled: Updater.state === Updater.Available
        onClicked: Updater.install()
    }
}
