import QtQuick
import YtmDesktop

// Themes (14.5.4, ADR-0263): the five built-in themes (Daylight is the light one, ADR-0315),
// "System colours" when the phone offers dynamic colour (Android 12+; hidden on Android 11) and
// the user's own, as one-line rows with three swatches. Choosing one applies it at once (the
// sheet stays, so themes can be compared); while following the system it fills that slot
// (ThemeManager.choose, ADR-0316). The full page with previews and import is MThemesPage.
MBottomSheet {
    id: sheet
    title: qsTr("Theme")
    MText {
        x: MTokens.space.xl
        width: parent.width - 2 * MTokens.space.xl
        role: "title"
        text: sheet.title
        Accessible.role: Accessible.Heading
        Accessible.name: text
        Accessible.ignored: false
    }
    Item { width: 1; height: MTokens.space.s }
    Repeater {
        model: ThemeManager.themes
        delegate: ThemeRow {}
    }
    component ThemeRow: MListRow {
        id: row
        required property var modelData
        readonly property bool current: modelData.id === ThemeManager.currentId
        objectName: "themeRow_" + modelData.id
        width: sheet.contentArea.width
        size: "oneLine"
        leading: "none"
        title: modelData.name
        showMore: false
        Accessible.role: Accessible.RadioButton
        Accessible.checkable: true
        Accessible.checked: current
        leftPadding: MTokens.space.xl
        rightPadding: MTokens.space.l
        onClicked: {
            if (ThemeManager.choose(modelData.id))
                MobilePlatform.haptic("confirm")
        }
        trailing: Row {
            spacing: MTokens.space.xs
            Repeater {
                model: ["background", "surface", "accent"]
                delegate: Rectangle {
                    required property string modelData
                    width: 20
                    height: 20
                    radius: 10
                    color: row.modelData.colors[modelData]
                    border.width: 1
                    border.color: Theme.divider
                }
            }
            Item { width: MTokens.space.s; height: 1 }
            Icon {
                anchors.verticalCenter: parent.verticalCenter
                name: "check"
                size: MTokens.icon
                color: Theme.accent
                opacity: row.current ? 1 : 0
            }
        }
    }
}
