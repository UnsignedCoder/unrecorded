import QtQuick
import YtmDesktop

// One choice from a short list (14.6.6): Android's settings pattern, a row showing the current
// value that opens radio rows. A bottom sheet rather than segmented buttons, so four options
// with long labels still fit at 200 % font and in other languages. One lives in the shell's
// overlay layer; pages ask through their `choiceRequested(request)` signal:
//     { title, options: [{ value, label, description }], value, onChosen(value) }
// Choosing applies and closes; Back or the scrim close without a change.
MBottomSheet {
    id: sheet
    objectName: "choiceSheet"
    title: request ? request.title : ""
    property var request: null

    function ask(req, origin) {
        request = req
        open(origin || null)
    }
    function choose(value) {
        const run = request ? request.onChosen : null
        const changed = !request || request.value !== value
        dismiss()
        if (changed && typeof run === "function")
            run(value)
    }
    onClosed: Qt.callLater(() => { if (!sheet.opened) sheet.request = null })

    MText {
        x: MTokens.space.xl
        width: sheet.contentArea.width - 2 * MTokens.space.xl
        role: "title"
        text: sheet.title
        wrapMode: Text.Wrap
        elide: Text.ElideNone
        Accessible.role: Accessible.Heading
        Accessible.name: text
        Accessible.ignored: false
    }
    Item { width: 1; height: MTokens.space.s }
    Repeater {
        model: sheet.request ? sheet.request.options : []
        delegate: MListRow {
            id: option
            required property var modelData
            required property int index
            readonly property bool current: sheet.request !== null && modelData.value === sheet.request.value
            objectName: "choice_" + String(modelData.value)
            width: sheet.contentArea.width
            size: modelData.description ? "twoLine" : "oneLine"
            leading: "none"
            title: modelData.label
            subtitle: modelData.description || ""
            showMore: false
            leftPadding: MTokens.space.xl
            rightPadding: MTokens.space.l
            Accessible.role: Accessible.RadioButton
            Accessible.checkable: true
            Accessible.checked: current
            onClicked: sheet.choose(modelData.value)
            trailing: Rectangle {
                width: 20
                height: 20
                radius: 10
                color: "transparent"
                border.width: 2
                border.color: option.current ? Theme.accent : Theme.textSecondary
                Rectangle {
                    anchors.centerIn: parent
                    width: 10
                    height: 10
                    radius: 5
                    color: Theme.accent
                    visible: option.current
                }
            }
        }
    }
    Item { width: 1; height: MTokens.space.s }
}
