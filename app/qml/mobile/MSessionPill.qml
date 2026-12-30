import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// The Jam / Connect pill (14.5.5): 32 dp, docked above the mini player while a Jam or a remote
// session is active ("Jam with 3 people", "Playing on Living-room PC"). Tap opens its sheet.
// The touch area is 48 dp (it reaches 8 dp above and below the pill).
T.AbstractButton {
    id: pill
    /** "jam", "connect" or "" (hidden). The shell picks: a Jam wins over Connect. */
    property string kind: Jam.connection === "connected" ? "jam" : Connect.remoteActive ? "connect" : ""
    readonly property int people: Jam.participants ? Jam.participants.length : 0
    readonly property string label: kind === "jam" ? (people > 1 ? qsTr("Jam with %1 people").arg(people) : qsTr("Jam: waiting for people"))
                                    : kind === "connect" ? qsTr("Playing on %1").arg(Connect.remoteDevice.name || qsTr("another device"))
                                    : ""

    visible: kind !== ""
    implicitHeight: MTokens.touchTarget
    focusPolicy: Qt.StrongFocus
    Accessible.role: Accessible.Button
    Accessible.name: label
    Accessible.onPressAction: pill.clicked()

    background: Rectangle {
        anchors.centerIn: parent
        width: parent.width
        height: Math.max(MTokens.pillHeight, labelText.implicitHeight + 8)
        radius: height / 2
        color: Theme.accent
        MStateLayer { radius: parent.radius; pressed: pill.pressed; tint: Theme.accentText }
        FocusRing { shown: pill.visualFocus; radius: parent.radius + 3 }
    }
    contentItem: Item {
        Row {
            anchors.centerIn: parent
            spacing: MTokens.space.s
            Icon {
                name: pill.kind === "jam" ? "jam" : "devices"
                size: 18
                color: Theme.accentText
                anchors.verticalCenter: parent.verticalCenter
            }
            MText {
                id: labelText
                role: "label"
                text: pill.label
                color: Theme.accentText
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }
}
