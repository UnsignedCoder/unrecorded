import QtQuick
import YtmDesktop

// The account sheet (14.5.2, MOBILE_UX.md "Navigation model"): the avatar's sheet, where the
// destinations the bar leaves out live: Settings, History, Themes, Liner Notes, Jam, Devices.
// Rare, so they sit up top (out of the thumb's way) behind one tap.
MBottomSheet {
    id: sheet
    title: qsTr("Account")
    property string accountName: ""
    /** An entry was chosen: "settings", "history", "themes", "liner", "jam", "devices". */
    signal chosen(string key)

    Item {
        width: sheet.contentArea.width
        height: Math.max(72, who.implicitHeight + 2 * MTokens.space.m)
        Rectangle {
            id: avatar
            x: MTokens.space.xl
            anchors.verticalCenter: parent.verticalCenter
            width: 48
            height: 48
            radius: 24
            color: Theme.accent
            MText {
                anchors.centerIn: parent
                visible: sheet.accountName !== ""
                role: "title"
                text: sheet.accountName.charAt(0).toUpperCase()
                color: Theme.accentText
            }
            Icon {
                anchors.centerIn: parent
                visible: sheet.accountName === ""
                name: "person"
                size: MTokens.icon
                color: Theme.accentText
            }
        }
        Column {
            id: who
            anchors.left: avatar.right
            anchors.leftMargin: MTokens.space.l
            anchors.right: parent.right
            anchors.rightMargin: MTokens.space.xl
            anchors.verticalCenter: parent.verticalCenter
            MText {
                width: parent.width
                role: "titleSmall"
                text: sheet.accountName !== "" ? sheet.accountName : qsTr("Not signed in")
                wrapMode: Text.Wrap
                maximumLineCount: 2
                Accessible.role: Accessible.Heading
                Accessible.name: text
                Accessible.ignored: false
            }
            MText {
                width: parent.width
                role: "caption"
                secondary: true
                text: sheet.accountName !== "" ? qsTr("YouTube Music account") : qsTr("Sign in to see your library")
                wrapMode: Text.Wrap
            }
        }
    }
    Rectangle { width: sheet.contentArea.width; height: 1; color: Theme.hairline }
    Repeater {
        model: [
            { key: "settings", icon: "settings", label: qsTr("Settings") },
            { key: "history", icon: "history", label: qsTr("History") },
            { key: "themes", icon: "palette", label: qsTr("Themes") },
            { key: "liner", icon: "liner-notes", label: qsTr("Liner Notes") },
            { key: "jam", icon: "jam", label: qsTr("Jam") },
            { key: "devices", icon: "devices", label: qsTr("Devices") }
        ]
        delegate: MListRow {
            required property var modelData
            objectName: "account_" + modelData.key
            width: sheet.contentArea.width
            size: "oneLine"
            leftPadding: MTokens.space.xl
            iconName: modelData.icon
            title: modelData.label
            showMore: false
            onClicked: sheet.chosen(modelData.key)
        }
    }
}
