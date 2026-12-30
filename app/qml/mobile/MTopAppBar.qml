import QtQuick
import YtmDesktop

// The top app bar (14.5.2): 64 dp under the status bar. A tab root shows its title and the
// avatar (the account sheet); a detail page shows Back and its title. Only rare or safe actions
// live up here (thumb reach): the avatar, a page's ⋮. It extends under the status bar
// (edge-to-edge) and takes a tonal fill once the page under it has scrolled.
Item {
    id: bar
    property string title: ""
    property bool showBack: false
    /** The page under it has scrolled: tonal fill. */
    property bool scrolled: false
    /** False while the page's own header shows the title (detail pages): it fades in on scroll. */
    property bool titleShown: true
    /** Status bar inset (dp). */
    property real topInset: 0
    property real sideMargin: 16
    /** The account's display name: the avatar shows its initial; empty = a person glyph. */
    property string accountName: ""
    property string accountPhoto: ""
    property bool showAvatar: !showBack
    /** Extra 48 dp buttons before the avatar. */
    default property alias actions: actionRow.data

    signal backClicked()
    signal avatarClicked()

    implicitHeight: topInset + MTokens.topAppBarHeight
    Accessible.role: Accessible.ToolBar
    Accessible.name: title

    /** Over an immersive page's artwork (ADR-0307): no fill until the page has scrolled. */
    property bool overContent: false

    Rectangle {
        anchors.fill: parent
        color: bar.scrolled ? Theme.surface : Theme.background
        opacity: bar.overContent && !bar.scrolled ? 0 : 1
        Behavior on color { ColorAnimation { duration: Theme.motion.normal } }
        Behavior on opacity { NumberAnimation { duration: Theme.motion.normal } }
    }
    Item {
        id: row
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: MTokens.topAppBarHeight
        MIconButton {
            id: back
            objectName: "topBarBack"
            visible: bar.showBack
            x: bar.sideMargin - MTokens.space.m
            anchors.verticalCenter: parent.verticalCenter
            iconName: "arrow-back"
            text: qsTr("Back")
            onClicked: bar.backClicked()
        }
        MText {
            id: titleText
            objectName: "topBarTitle"
            anchors.left: bar.showBack ? back.right : parent.left
            anchors.leftMargin: bar.showBack ? MTokens.space.xs : bar.sideMargin
            anchors.right: trailing.left
            anchors.rightMargin: MTokens.space.s
            anchors.verticalCenter: parent.verticalCenter
            role: bar.showBack ? "title" : "headline"
            text: bar.title
            // A long title at a big font size shrinks a little before it elides ("Data and
            // downloads" at 200 %); the accessible name is always the whole title.
            fontSizeMode: Text.HorizontalFit
            minimumPixelSize: Math.round(font.pixelSize * 0.75)
            opacity: bar.titleShown ? 1 : 0
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: Theme.motion.fast } }
            Accessible.role: Accessible.Heading
            Accessible.name: text
            Accessible.ignored: false
        }
        Row {
            id: trailing
            anchors.right: parent.right
            anchors.rightMargin: bar.sideMargin - MTokens.space.s
            anchors.verticalCenter: parent.verticalCenter
            Row { id: actionRow }
            MIconButton {
                id: avatar
                objectName: "avatarButton"
                visible: bar.showAvatar
                text: bar.accountName !== "" ? qsTr("Account: %1").arg(bar.accountName) : qsTr("Account")
                visualSize: MTokens.avatar
                onClicked: bar.avatarClicked()
                contentItem: Item {
                    Rectangle {
                        anchors.centerIn: parent
                        width: MTokens.avatar
                        height: MTokens.avatar
                        radius: width / 2
                        color: Theme.accent
                        MText {
                            anchors.centerIn: parent
                            visible: bar.accountName !== ""
                            role: "label"
                            text: bar.accountName.charAt(0).toUpperCase()
                            color: Theme.accentText
                        }
                        Icon {
                            anchors.centerIn: parent
                            visible: bar.accountName === ""
                            name: "person"
                            size: MTokens.iconSmall
                            color: Theme.accentText
                        }
                    }
                }
            }
        }
    }
}
