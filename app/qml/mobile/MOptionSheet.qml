import QtQuick
import YtmDesktop

// Pick one of a few options in a bottom sheet (14.6.3: the Library's sort order). A heading,
// then one 56 dp row per option with a check on the current one (announced as radio buttons);
// choosing closes the sheet and emits chosen(key). A page owns it (MPageSheet: set `host`).
MPageSheet {
    id: sheet
    /** [{key, label}] */
    property var options: []
    property string current: ""
    signal chosen(string key)

    MText {
        x: MTokens.space.xl
        width: parent.width - 2 * MTokens.space.xl
        height: Math.max(MTokens.touchTarget, implicitHeight)
        role: "titleSmall"
        text: sheet.title
        wrapMode: Text.Wrap
        maximumLineCount: 2
        Accessible.role: Accessible.Heading
        Accessible.name: text
        Accessible.ignored: false
    }
    Repeater {
        model: sheet.options
        delegate: MListRow {
            required property var modelData
            readonly property bool selected: modelData.key === sheet.current
            objectName: "option_" + modelData.key
            width: parent ? parent.width : 0
            size: "oneLine"
            leading: "icon"
            iconName: selected ? "check" : ""
            title: modelData.label
            showMore: false
            Accessible.role: Accessible.RadioButton
            Accessible.checkable: true
            Accessible.checked: selected
            onClicked: {
                sheet.dismiss()
                if (!selected)
                    sheet.chosen(modelData.key)
            }
        }
    }
}
