import QtQuick
import YtmDesktop

// One numbered step of a how-to (the Spotify app guide on the Migrate & sync page): a number
// badge, a title, an optional explanation and optional controls (the default property).
Row {
    id: step
    /** The step's number. */
    property int number: 1
    /** What to do (plain text). */
    property string title
    /** More detail (plain text), or empty. */
    property string detail: ""
    /** Controls under the text (buttons, a field). */
    default property alias extra: extraSlot.data

    spacing: Theme.spacing.m
    Accessible.role: Accessible.ListItem
    Accessible.name: qsTr("Step %1: %2").arg(number).arg(title)

    Rectangle {
        width: 28
        height: 28
        radius: 14
        color: Theme.surfaceRaised
        Label { anchors.centerIn: parent; role: "title"; text: step.number }
    }
    Column {
        width: step.width - 28 - Theme.spacing.m
        spacing: Theme.spacing.xs
        Label { width: parent.width; wrapMode: Text.Wrap; role: "title"; text: step.title }
        Label { width: parent.width; wrapMode: Text.Wrap; secondary: true; visible: step.detail !== ""; text: step.detail }
        Column { id: extraSlot; width: parent.width; spacing: Theme.spacing.xs }
    }
}
