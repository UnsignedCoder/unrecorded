import QtQuick
import YtmDesktop

// A small status pill ("Resyncing", "Reconnecting", "Hard-seek sync"). `tone`: "warn" or "info".
Rectangle {
    id: pill
    property string text
    property string tone: "info"
    implicitWidth: label.implicitWidth + Theme.spacing.m * 2
    implicitHeight: 24
    radius: Theme.radius.pill
    color: tone === "warn" ? Theme.danger : Theme.surfaceRaised
    Accessible.role: Accessible.StaticText
    Accessible.name: text

    Label {
        id: label
        anchors.centerIn: parent
        role: "caption"
        text: pill.text
        color: pill.tone === "warn" ? Theme.accentText : Theme.textPrimary
    }
    SequentialAnimation on opacity {
        running: pill.visible && pill.tone === "warn"
        loops: Animation.Infinite
        NumberAnimation { to: 0.6; duration: Theme.motion.slow }
        NumberAnimation { to: 1.0; duration: Theme.motion.slow }
    }
}
