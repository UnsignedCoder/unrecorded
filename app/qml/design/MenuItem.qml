import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// One entry of ContextMenu: optional icon + text, and an optional trailing badge ("Default").
T.MenuItem {
    id: control
    property string iconName: ""
    /** Short accent tag after the text (empty = none). Plain text. */
    property string badge: ""
    /** Keep the icon's space when there is no icon, so a checklist's labels line up (device picker). */
    property bool reserveIcon: false
    /**
     * Whether the entry belongs in the menu now. Menus set this rather than `visible`: the phone's
     * context sheet reads the same menus as an action list without showing the popup, and an
     * unshown popup's items always read as invisible (ADR-0283).
     */
    property bool shown: true
    /** A destructive entry (remove, delete): the phone's sheet puts it last, in the danger colour. */
    property bool destructive: false
    implicitWidth: 240
    implicitHeight: 36
    visible: shown
    // Hidden entries collapse, so menus can show items conditionally (TrackMenu, CardMenu).
    height: visible ? implicitHeight : 0
    leftPadding: Theme.spacing.m
    rightPadding: Theme.spacing.m
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.body
    Accessible.name: text

    contentItem: Row {
        spacing: Theme.spacing.m
        Icon {
            name: control.iconName
            visible: control.iconName !== "" || control.reserveIcon
            size: 18
            color: control.enabled ? Theme.textPrimary : Theme.textDisabled
            anchors.verticalCenter: parent.verticalCenter
        }
        Text {
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            text: control.text
            font: control.font
            color: control.enabled ? Theme.textPrimary : Theme.textDisabled
            anchors.verticalCenter: parent.verticalCenter
        }
        Rectangle {
            objectName: "menuItemBadge"
            visible: control.badge !== ""
            anchors.verticalCenter: parent.verticalCenter
            width: badgeText.implicitWidth + Theme.spacing.m
            height: badgeText.implicitHeight + 4
            radius: height / 2
            color: "transparent"
            border.width: 1
            border.color: Theme.accent
            Text {
                id: badgeText
                anchors.centerIn: parent
                textFormat: Text.PlainText
                text: control.badge
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.caption
                color: Theme.accent
            }
        }
    }
    background: Rectangle {
        radius: Theme.radius.s
        color: control.highlighted ? Theme.hover : "transparent"
    }
}
