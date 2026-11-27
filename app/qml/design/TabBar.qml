import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Underlined tab bar (Library: Playlists / Songs / Albums / Artists; Now Playing: Up next / Lyrics / Related).
// Give it `model: ["Playlists", "Albums", ...]`; `currentIndex` is the selected tab.
// The underline slides to the selected tab (Theme.motion.normal, ADR-0150).
T.TabBar {
    id: control
    property var model: []
    implicitHeight: 44
    spacing: Theme.spacing.l

    Repeater {
        model: control.model
        delegate: T.TabButton {
            id: tab
            required property string modelData
            text: modelData
            implicitWidth: label.implicitWidth + Theme.spacing.s
            implicitHeight: control.implicitHeight
            focusPolicy: Qt.StrongFocus
            Accessible.name: text
            contentItem: Text {
                textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                id: label
                text: tab.text
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                color: tab.checked ? Theme.textPrimary : Theme.textSecondary
                Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.body
                font.weight: tab.checked ? Font.DemiBold : Font.Normal
            }
            background: Item {
                FocusRing { shown: tab.activeFocus }
            }
        }
    }
    contentItem: ListView {
        model: control.contentModel
        currentIndex: control.currentIndex
        spacing: control.spacing
        orientation: ListView.Horizontal
        boundsBehavior: Flickable.StopAtBounds
        interactive: false
        // One underline that slides between tabs (instead of one per tab popping on and off).
        highlightFollowsCurrentItem: true
        highlightMoveVelocity: -1
        highlightResizeVelocity: -1
        highlightMoveDuration: Theme.motion.normal
        highlightResizeDuration: Theme.motion.normal
        highlight: Item {
            z: 2
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 2
                radius: 1
                color: Theme.textPrimary
            }
        }
    }
    background: Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: Theme.divider
    }
}
