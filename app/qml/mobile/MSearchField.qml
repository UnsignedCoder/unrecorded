import QtQuick
import YtmDesktop

// The search field (14.5.2, 14.6.2): a 56 dp pill at the top of the Search tab, in thumb-friendly
// reach of the keyboard. `accepted(text)` on Enter; `displayText` includes text the keyboard is
// still composing (IME pre-edit), so live results follow what the user sees. The clear button is
// a 48 dp target: it empties the field, keeps the keyboard up and says `cleared()`.
FocusScope {
    id: root
    property alias text: input.text
    /** The text as shown, including IME pre-edit. */
    readonly property alias displayText: input.displayText
    /** The field has the keyboard. */
    readonly property bool editing: input.activeFocus
    property string placeholder: qsTr("Search songs, albums, artists")
    property string shortPlaceholder: qsTr("Search")
    signal accepted(string text)
    signal cleared()

    /** Puts the cursor in the field (the keyboard comes up). */
    function edit() {
        input.forceActiveFocus()
        Qt.inputMethod.show()
    }
    /** Hides the keyboard: the results get the whole screen. */
    function done() {
        Qt.inputMethod.commit()
        input.focus = false
        Qt.inputMethod.hide()
    }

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
        EnterKey.type: Qt.EnterKeySearch // the keyboard's action key reads "Search"
        maximumLength: 200
        Accessible.ignored: true
        onAccepted: root.accepted(text)
        MText {
            id: hint
            anchors.fill: parent
            visible: input.displayText === ""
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
        visible: input.displayText !== ""
        anchors.right: parent.right
        anchors.rightMargin: MTokens.space.xs
        anchors.verticalCenter: parent.verticalCenter
        iconName: "close"
        text: qsTr("Clear search")
        onClicked: {
            Qt.inputMethod.reset() // drop any pre-edit too
            input.clear()
            root.edit()
            root.cleared()
        }
    }
}
