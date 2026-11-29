pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// The devices button (plan 10.10.5) in the player bar and the full-screen player, next to the Jam
// button. It lights up while another of your devices plays. Clicking it opens the Connect panel
// above it.
Item {
    id: root
    /** Button size (the full-screen player uses a smaller glyph). */
    property real iconSize: 22
    /** The panel (tests). */
    readonly property alias panel: panel
    /** The button (tests). */
    readonly property alias button: button

    implicitWidth: button.implicitWidth
    implicitHeight: button.implicitHeight

    IconButton {
        id: button
        objectName: "playerDevices"
        anchors.fill: parent
        iconName: "devices"
        iconSize: root.iconSize
        active: Connect.remoteActive
        toolTip: Connect.remoteActive ? qsTr("Playing on %1").arg(Connect.remoteDevice.name || "") : qsTr("Devices")
        onClicked: panel.opened ? panel.close() : panel.open()
    }

    T.Popup {
        id: panel
        objectName: "connectPanel"
        width: 380
        x: Math.round((root.width - width) / 2)
        y: -height - Theme.spacing.s
        margins: Theme.spacing.s
        padding: Theme.spacing.m
        focus: true
        closePolicy: T.Popup.CloseOnEscape | T.Popup.CloseOnPressOutsideParent
        implicitHeight: contentItem.implicitHeight + topPadding + bottomPadding
        background: Surface { radius: Theme.radius.l; elevated: true; solid: true; tint: Theme.tooltip }
        transformOrigin: T.Popup.Bottom
        enter: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.fast; easing.type: Easing.OutCubic }
            NumberAnimation { property: "scale"; from: 0.96; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
        }
        exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: Theme.motion.fast } }
        contentItem: ConnectPanel {
            width: panel.availableWidth
            onDone: panel.close()
        }
    }
}
