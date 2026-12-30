import QtQuick
import YtmDesktop

// Settings (14.5.2 placeholder for 14.6.6): the categories as one list, here with the phone's
// own switches (haptics, reduced motion follows the system) so the controls can be tried.
MPage {
    id: page
    title: qsTr("Settings")
    flickable: list
    /** Asks the shell to open the theme sheet. */
    signal themesRequested()

    Flickable {
        id: list
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.height + page.bottomClearance
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: column
            width: list.width
            MSettingsHeader { text: qsTr("Appearance"); sideMargin: page.sideMargin }
            MListRow {
                objectName: "settingsTheme"
                width: parent.width
                size: "oneLine"
                iconName: "palette"
                title: qsTr("Theme")
                subtitle: {
                    const t = ThemeManager.themes.find(x => x.id === ThemeManager.currentId)
                    return t ? t.name : ""
                }
                showMore: false
                onClicked: page.themesRequested()
            }
            MSettingsHeader { text: qsTr("Playback"); sideMargin: page.sideMargin }
            MSwitch {
                objectName: "settingsHaptics"
                width: parent.width
                text: qsTr("Haptic feedback")
                description: qsTr("A short vibration on long-press, skip and toggles")
                checked: MobilePlatform.hapticsEnabled
                onToggled: MobilePlatform.hapticsEnabled = checked
            }
            MSwitch {
                width: parent.width
                text: qsTr("Keep the screen on in Now Playing")
            }
            Item {
                width: parent.width
                height: quality.height + MTokens.space.l
                MSegmented {
                    id: quality
                    x: page.sideMargin
                    width: parent.width - 2 * page.sideMargin
                    name: qsTr("Streaming quality")
                    model: [qsTr("Low"), qsTr("Normal"), qsTr("High")]
                    currentIndex: 1
                    onActivated: index => currentIndex = index
                }
            }
            MSettingsHeader { text: qsTr("About"); sideMargin: page.sideMargin }
            MListRow {
                width: parent.width
                size: "oneLine"
                iconName: "info"
                title: qsTr("Unrecorded")
                subtitle: qsTr("Phone shell preview")
                showMore: false
            }
        }
    }
}
