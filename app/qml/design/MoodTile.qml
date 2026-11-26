import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A mood/genre button (Explore, "Moods & genres"): a raised tile with an accent stripe.
// `card` is a mood card map (title, browseId, browseParams). Emits `opened(card)`.
T.ItemDelegate {
    id: control
    property var card: ({})
    signal opened(var card)

    implicitWidth: 200
    implicitHeight: 48
    focusPolicy: Qt.StrongFocus
    // Enter/Return activate like Space (Qt Quick only maps Space on Windows), plan 9.8.
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    hoverEnabled: true
    Accessible.name: card.title || ""
    onClicked: opened(card)

    contentItem: Text {
        textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
        leftPadding: Theme.spacing.l
        rightPadding: Theme.spacing.s
        text: control.card.title || ""
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
        color: Theme.textPrimary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.font.body
        font.weight: Font.DemiBold
    }
    background: Rectangle {
        radius: Theme.radius.s
        color: control.down ? Theme.pressed : control.hovered ? Theme.hover : Theme.surfaceRaised
        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        Rectangle {
            width: 4
            height: parent.height - Theme.spacing.s * 2
            anchors.left: parent.left
            anchors.leftMargin: Theme.spacing.xs
            anchors.verticalCenter: parent.verticalCenter
            radius: 2
            color: Theme.accent
        }
        FocusRing { shown: control.activeFocus; radius: Theme.radius.s + 2 }
    }
}
