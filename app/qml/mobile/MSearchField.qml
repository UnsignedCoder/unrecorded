import QtQuick
import YtmDesktop

// The search field (14.5.2 placeholder for 14.6.2): a 56 dp pill at the top of the Search tab,
// in thumb-friendly reach of the keyboard. Plain text in, `accepted(text)` out; the clear button
// is a 48 dp target.
FocusScope {
    id: root
    property alias text: input.text
    property string placeholder: qsTr("Search songs, albums, artists")
    property string shortPlaceholder: qsTr("Search")
    signal accepted(string text)

    implicitHeight: Math.max(56, input.implicitHeight + 2 * MTokens.space.l)
    Accessible.role: Accessible.EditableText
    Accessible.name: qsTr("Search")
    Accessible.description: placeholder

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: Theme.surfaceRaised
        border.width: input.activeFocus ? 2 : 0
        border.color: Theme.accent
    }
    Icon {
        id: glass
        x: MTokens.space.l
        anchors.verticalCenter: parent.verticalCenter
        name: "search"
        size: MTokens.icon
        color: Theme.textSecondary
    }
    TextInput {
        id: input
        objectName: "searchInput"
        anchors.left: glass.right
        anchors.leftMargin: MTokens.space.l
        anchors.right: clear.visible ? clear.left : parent.right
        anchors.rightMargin: clear.visible ? 0 : MTokens.space.l
        anchors.verticalCenter: parent.verticalCenter
        focus: true
        color: Theme.textPrimary
        selectionColor: Theme.accent
        selectedTextColor: Theme.accentText
        font.family: Theme.fontFamily
        font.pixelSize: MTokens.fontSize("titleSmall")
        clip: true
        inputMethodHints: Qt.ImhNoPredictiveText
        maximumLength: 200
        Accessible.ignored: true
        onAccepted: root.accepted(text)
        MText {
            id: hint
            anchors.fill: parent
            visible: input.text === ""
            role: "titleSmall"
            font.weight: Font.Normal
            secondary: true
            // Big fonts: the short hint rather than an elided long one.
            text: fullHint.advanceWidth <= width ? root.placeholder : root.shortPlaceholder
            TextMetrics { id: fullHint; font: hint.font; text: root.placeholder }
        }
    }
    MIconButton {
        id: clear
        objectName: "searchClear"
        visible: input.text !== ""
        anchors.right: parent.right
        anchors.rightMargin: MTokens.space.xs
        anchors.verticalCenter: parent.verticalCenter
        iconName: "close"
        text: qsTr("Clear search")
        onClicked: {
            input.clear()
            input.forceActiveFocus()
        }
    }
}
