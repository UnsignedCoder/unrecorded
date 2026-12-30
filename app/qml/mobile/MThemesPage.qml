import QtQuick
import QtQuick.Templates as T
import QtQuick.Dialogs
import YtmDesktop

// Themes (14.6.6, ADR-0315, ADR-0316, ADR-0318): every theme as a preview card, a small mock of
// the app in the theme's own colours (page, a raised row, text, a filled button), so a theme can
// be judged before it is applied. Tapping applies it (through ThemeManager.choose: while the app
// follows the system's light or dark mode, the theme fills the slot of its own brightness). Your
// own themes can be deleted (with a confirmation; the delete button or a long-press). "Import theme" opens
// the system file picker through MobilePlatform; off Android, where there is none, Qt's file
// dialog stands in. Imports are validated and re-serialised in C++ (64 KB cap, allowlisted
// tokens; THEMING_AND_SKINS.md).
MPage {
    id: page
    title: (route.props && route.props.title) || qsTr("Themes")
    flickable: list

    signal confirmRequested(var request)

    readonly property int columns: Math.max(2, Math.floor((width - 2 * sideMargin + MTokens.space.m) / (156 + MTokens.space.m)))
    readonly property real cardWidth: (width - 2 * sideMargin - (columns - 1) * MTokens.space.m) / columns

    function nameOf(id) {
        const t = ThemeManager.themes.find(x => x.id === id)
        return t ? t.name : qsTr("Edited theme")
    }
    function pick(theme) {
        if (ThemeManager.choose(theme.id))
            MobilePlatform.haptic("confirm")
    }
    function askRemove(theme) {
        page.confirmRequested({
            title: qsTr("Delete %1?").arg(theme.name),
            body: qsTr("The theme is deleted from this phone. If it's in use, the default theme comes back."),
            acceptText: qsTr("Delete"),
            destructive: true,
            onAccepted: () => {
                if (ThemeManager.remove(theme.id))
                    page.toast(qsTr("Deleted %1").arg(theme.name), "", null)
            }
        })
    }
    /** The system picker on Android; Qt's file dialog where there is none (the desktop preview). */
    function importTheme() {
        if (!MobilePlatform.pickFile("theme", ["application/json", "application/octet-stream"]))
            fallbackDialog.open()
    }
    function imported(file) {
        if (!file || String(file) === "")
            return // cancelled
        const id = ThemeManager.importTheme(file)
        if (id === "") {
            page.toast(qsTr("Couldn't import the theme: %1").arg(ThemeManager.problems.join(", ") || qsTr("not a theme file")), "", null)
            return
        }
        ThemeManager.choose(id)
        const skipped = ThemeManager.problems.length
        page.toast(skipped > 0 ? qsTr("Imported %1 (%n values ignored)", "", skipped).arg(page.nameOf(id)) : qsTr("Imported %1").arg(page.nameOf(id)), "", null)
    }
    Connections {
        target: MobilePlatform
        function onFilePicked(purpose, file) {
            if (purpose === "theme")
                page.imported(file)
        }
    }
    FileDialog {
        id: fallbackDialog
        title: qsTr("Import a theme")
        nameFilters: [qsTr("Themes (*.ytmtheme *.json)")]
        onAccepted: page.imported(selectedFile)
    }

    Flickable {
        id: list
        objectName: "themesList"
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.height + page.bottomClearance
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: column
            width: list.width
            MSwitch {
                objectName: "themesFollowSystem"
                width: parent.width
                leftPadding: page.sideMargin
                rightPadding: page.sideMargin
                text: qsTr("Follow the system's dark theme")
                description: ThemeManager.followSystem
                             ? qsTr("Light mode: %1. Dark mode: %2.").arg(page.nameOf(ThemeManager.lightThemeId)).arg(page.nameOf(ThemeManager.darkThemeId))
                             : qsTr("Switch between a light and a dark theme with the phone")
                checked: ThemeManager.followSystem
                onToggled: ThemeManager.followSystem = checked
            }
            MText {
                objectName: "themesHint"
                visible: ThemeManager.followSystem
                width: parent.width
                leftPadding: page.sideMargin
                rightPadding: page.sideMargin
                bottomPadding: MTokens.space.s
                role: "body"
                secondary: true
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: qsTr("Choosing a light theme sets the one for light mode; a dark one, for dark mode.")
                Accessible.role: Accessible.StaticText
                Accessible.name: text
                Accessible.ignored: false
            }
            Item { width: 1; height: MTokens.space.s }
            Flow {
                id: grid
                objectName: "themeGrid"
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                spacing: MTokens.space.m
                Repeater {
                    model: ThemeManager.themes
                    delegate: PreviewCard {}
                }
            }
            Item { width: 1; height: MTokens.space.l }
            MButton {
                objectName: "importTheme"
                x: page.sideMargin
                variant: "tonal"
                iconName: "add"
                text: MobilePlatform.pickingFile ? qsTr("Choosing a file…") : qsTr("Import theme")
                enabled: !MobilePlatform.pickingFile
                onClicked: page.importTheme()
            }
            MText {
                width: parent.width
                leftPadding: page.sideMargin
                rightPadding: page.sideMargin
                topPadding: MTokens.space.s
                role: "body"
                secondary: true
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: qsTr("A theme is a .ytmtheme or .json file of colours, made in Unrecorded on a computer or shared by someone. Only colours and timings are read from it.")
                Accessible.role: Accessible.StaticText
                Accessible.name: text
                Accessible.ignored: false
            }
        }
    }

    component PreviewCard: T.AbstractButton {
        id: card
        required property var modelData
        readonly property var c: modelData.colors
        readonly property bool current: modelData.id === ThemeManager.currentId
        readonly property string slot: !ThemeManager.followSystem ? ""
                                       : modelData.id === ThemeManager.lightThemeId ? qsTr("Light mode")
                                       : modelData.id === ThemeManager.darkThemeId ? qsTr("Dark mode") : ""
        objectName: "themeCard_" + modelData.id
        width: page.cardWidth
        implicitHeight: mock.height + caption.implicitHeight + MTokens.space.s
        height: implicitHeight
        focusPolicy: Qt.StrongFocus
        Accessible.role: Accessible.RadioButton
        Accessible.checkable: true
        Accessible.checked: current
        Accessible.name: modelData.name + ", " + (modelData.dark ? qsTr("dark theme") : qsTr("light theme")) + (slot !== "" ? ", " + qsTr("used in %1").arg(slot.toLowerCase()) : "")
        Accessible.onPressAction: card.clicked()
        /** Delete is the one gesture-only action: named for TalkBack too (ADR-0283). */
        readonly property var a11yActions: modelData.builtin ? [] : [{ name: qsTr("Delete %1").arg(modelData.name), run: () => page.askRemove(card.modelData) }]
        onClicked: page.pick(modelData)
        onPressAndHold: {
            if (modelData.builtin)
                return
            MobilePlatform.haptic("longPress")
            page.askRemove(modelData)
        }

        contentItem: Item {}
        background: Item {
            // The mock: the theme's own page, a raised row with text, and a filled button.
            Rectangle {
                id: mock
                width: parent.width
                height: Math.round(width * 0.78)
                radius: MTokens.radius.m
                color: card.c.background
                border.width: card.current ? 3 : 1
                border.color: card.current ? Theme.accent : Theme.divider
                clip: true
                scale: card.pressed ? MTokens.pressedScale : 1
                Behavior on scale { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }
                Column {
                    x: 12
                    y: 12
                    width: parent.width - 24
                    spacing: 6
                    Rectangle { width: parent.width * 0.55; height: 8; radius: 4; color: card.c.textPrimary }
                    Rectangle { width: parent.width * 0.35; height: 6; radius: 3; color: card.c.textSecondary }
                    Item { width: 1; height: 2 }
                    Rectangle {
                        width: parent.width
                        height: 28
                        radius: 8
                        color: card.c.surface
                        Rectangle { x: 6; anchors.verticalCenter: parent.verticalCenter; width: 16; height: 16; radius: 4; color: card.c.accent }
                        Rectangle { x: 28; y: 7; width: parent.width * 0.45; height: 5; radius: 2.5; color: card.c.textPrimary }
                        Rectangle { x: 28; y: 16; width: parent.width * 0.3; height: 4; radius: 2; color: card.c.textSecondary }
                    }
                }
                Rectangle {
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.margins: 10
                    width: 40
                    height: 18
                    radius: 9
                    color: card.c.accent
                    Rectangle { anchors.centerIn: parent; width: 18; height: 4; radius: 2; color: card.c.accentText }
                }
                // The current theme: a check badge in the accent of the app now.
                Rectangle {
                    visible: card.current
                    x: 8
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 8
                    width: 24
                    height: 24
                    radius: 12
                    color: Theme.accent
                    Icon { anchors.centerIn: parent; name: "check"; size: 16; color: Theme.accentText }
                }
            }
            FocusRing { anchors.fill: mock; shown: card.visualFocus; radius: MTokens.radius.m + 3 }
            Item {
                id: caption
                anchors.top: mock.bottom
                anchors.topMargin: MTokens.space.xs
                width: parent.width
                implicitHeight: Math.max(names.implicitHeight, card.modelData.builtin ? 0 : MTokens.touchTarget)
                Column {
                    id: names
                    anchors.left: parent.left
                    anchors.right: remove.visible ? remove.left : parent.right
                    MText {
                        width: parent.width
                        role: "label"
                        text: card.modelData.name
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                    }
                    MText {
                        width: parent.width
                        visible: text !== ""
                        role: "caption"
                        secondary: true
                        text: card.slot !== "" ? card.slot : (card.current ? qsTr("In use") : "")
                        wrapMode: Text.Wrap
                    }
                }
                MIconButton {
                    id: remove
                    objectName: "removeTheme"
                    visible: !card.modelData.builtin
                    anchors.right: parent.right
                    anchors.rightMargin: -MTokens.space.s
                    iconName: "remove"
                    iconColor: Theme.textSecondary
                    text: qsTr("Delete %1").arg(card.modelData.name)
                    onClicked: page.askRemove(card.modelData)
                }
            }
        }
    }
}
