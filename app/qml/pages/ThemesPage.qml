import QtQuick
import QtQuick.Templates as T
import QtQuick.Dialogs
import YtmDesktop

// Appearance (plan 6.6): pick a theme, import a .ytmtheme, edit colours live, save or export.
Flickable {
    id: page
    clip: true
    contentHeight: column.implicitHeight + Theme.spacing.xxl
    boundsBehavior: Flickable.StopAtBounds

    function nameOf(id) {
        const t = ThemeManager.themes.find(x => x.id === id)
        return t ? t.name : id
    }

    FileDialog {
        id: importDialog
        title: qsTr("Import a theme")
        nameFilters: [qsTr("Themes (*.ytmtheme *.json)")]
        onAccepted: ThemeManager.importTheme(selectedFile)
    }

    Column {
        id: column
        x: Theme.spacing.xl
        y: Theme.spacing.l
        width: page.width - Theme.spacing.xl * 2
        spacing: Theme.spacing.xl

        Row {
            spacing: Theme.spacing.l
            Label { role: "display"; text: qsTr("Appearance") }
            Button {
                anchors.verticalCenter: parent.verticalCenter
                variant: "tonal"
                iconName: "add"
                text: qsTr("Import theme")
                onClicked: importDialog.open()
            }
        }

        // ADR-0316: two slots, a light and a dark theme, picked by Windows' app mode. A theme
        // chosen while following goes into the slot of its own brightness.
        Column {
            width: parent.width
            spacing: Theme.spacing.xs
            Toggle {
                objectName: "followSystemToggle"
                width: parent.width
                text: qsTr("Follow Windows' light or dark mode")
                checked: ThemeManager.followSystem
                onToggled: ThemeManager.followSystem = checked
            }
            Label {
                visible: ThemeManager.followSystem
                width: parent.width
                wrapMode: Text.Wrap
                role: "caption"
                secondary: true
                text: qsTr("Light mode: %1. Dark mode: %2. Pick a theme below to change the one for its mode.")
                      .arg(page.nameOf(ThemeManager.lightThemeId)).arg(page.nameOf(ThemeManager.darkThemeId))
            }
        }

        // Rejected tokens from the last import/edit (themes are data: anything not allowlisted is dropped).
        Column {
            visible: ThemeManager.problems.length > 0
            spacing: 2
            Label { role: "caption"; color: Theme.danger; text: qsTr("Some theme values were ignored:") }
            Repeater {
                model: ThemeManager.problems
                delegate: Label { required property string modelData; role: "caption"; secondary: true; text: "• " + modelData }
            }
        }

        Flow {
            width: parent.width
            spacing: Theme.spacing.l
            Repeater {
                model: ThemeManager.themes
                delegate: T.ItemDelegate {
                    id: tile
                    required property var modelData
                    readonly property bool current: ThemeManager.currentId === modelData.id
                    width: 200
                    height: 150
                    focusPolicy: Qt.StrongFocus
                    Accessible.name: modelData.name + (current ? qsTr(", selected") : "")
                    onClicked: ThemeManager.choose(modelData.id)
                    background: Rectangle {
                        radius: Theme.radius.l
                        color: tile.modelData.colors.background
                        border.width: tile.current ? 2 : 1
                        border.color: tile.current ? Theme.accent : Theme.divider
                        FocusRing { shown: tile.activeFocus; radius: Theme.radius.l + 2 }
                    }
                    contentItem: Column {
                        padding: Theme.spacing.m
                        spacing: Theme.spacing.s
                        Rectangle { width: 168; height: 56; radius: Theme.radius.m; color: tile.modelData.colors.surface
                            Rectangle { x: 10; y: 12; width: 60; height: 8; radius: 4; color: tile.modelData.colors.textPrimary }
                            Rectangle { x: 10; y: 28; width: 90; height: 6; radius: 3; color: tile.modelData.colors.textPrimary; opacity: 0.5 }
                            Rectangle { anchors.right: parent.right; anchors.rightMargin: 10; anchors.verticalCenter: parent.verticalCenter
                                        width: 24; height: 24; radius: 12; color: tile.modelData.colors.accent }
                        }
                        Text { textFormat: Text.PlainText; text: tile.modelData.name; color: tile.modelData.colors.textPrimary; font.family: Theme.fontFamily; font.pixelSize: Theme.font.body; font.weight: Font.DemiBold }
                        Text {
                            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                            text: tile.current ? qsTr("In use") : tile.modelData.builtin ? qsTr("Built-in") : qsTr("Custom")
                            color: tile.modelData.colors.textPrimary; opacity: 0.6
                            font.family: Theme.fontFamily; font.pixelSize: Theme.font.caption
                        }
                    }
                    IconButton {
                        visible: !tile.modelData.builtin
                        anchors.right: parent.right
                        anchors.top: parent.top
                        width: 32; height: 32; iconSize: 16
                        iconName: "close"
                        toolTip: qsTr("Delete theme")
                        onClicked: ThemeManager.remove(tile.modelData.id)
                    }
                }
            }
        }

        Label { role: "headline"; text: qsTr("Skins") }
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            secondary: true
            text: qsTr("A skin replaces parts of the app with its own QML (%1). Put skin folders in the skins folder. If a skin's files change, it stops and asks for your consent again%2.").arg("PlayerBar, Sidebar, LyricsView, ShareCard, VisualizerBackground").arg(SkinManager.devMode ? qsTr(" (skin developer mode is on: changes reload live)") : "")
        }
        Row {
            spacing: Theme.spacing.m
            Button { variant: "tonal"; text: qsTr("Open skins folder"); onClicked: Qt.openUrlExternally(SkinManager.folderUrl()) }
            Button { variant: "text"; text: qsTr("Rescan"); onClicked: SkinManager.rescan() }
            Button { variant: "text"; text: qsTr("Use the built-in look"); enabled: SkinManager.activeId !== ""; onClicked: SkinManager.deactivate() }
        }
        Column {
            width: parent.width
            spacing: Theme.spacing.s
            Repeater {
                model: SkinManager.skins
                delegate: Rectangle {
                    required property var modelData
                    width: parent.width
                    height: 64
                    radius: Theme.radius.m
                    color: Theme.surface
                    border.color: SkinManager.activeId === modelData.id ? Theme.accent : Theme.divider
                    Column {
                        x: Theme.spacing.l
                        anchors.verticalCenter: parent.verticalCenter
                        Label { role: "title"; text: modelData.name + (modelData.version ? "  " + modelData.version : "") }
                        Label {
                            role: "caption"
                            secondary: modelData.valid
                            color: modelData.valid ? Theme.textSecondary : Theme.danger
                            text: modelData.valid ? qsTr("Replaces %1%2").arg(modelData.overrides.join(", ")).arg(modelData.author ? qsTr(" · by %1").arg(modelData.author) : "")
                                                  : modelData.problems.join("; ")
                        }
                    }
                    Button {
                        anchors.right: parent.right
                        anchors.rightMargin: Theme.spacing.l
                        anchors.verticalCenter: parent.verticalCenter
                        enabled: modelData.valid && SkinManager.activeId !== modelData.id
                        text: SkinManager.activeId === modelData.id ? qsTr("In use") : qsTr("Use")
                        onClicked: SkinManager.activate(modelData.id)
                    }
                }
            }
            Label { visible: SkinManager.skins.length === 0; secondary: true; text: qsTr("No skins installed.") }
        }

        Label { role: "headline"; text: qsTr("Edit colours") }
        Label { secondary: true; text: qsTr("Changes apply instantly. Save them as your own theme to keep them.") }

        Grid {
            columns: page.width > 1000 ? 2 : 1
            columnSpacing: Theme.spacing.xxl
            rowSpacing: Theme.spacing.s
            Repeater {
                model: ThemeManager.colorTokens()
                delegate: Row {
                    id: tokenRow
                    required property string modelData
                    spacing: Theme.spacing.m
                    Rectangle {
                        width: 32; height: 32; radius: Theme.radius.s
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme[tokenRow.modelData]
                        border.color: Theme.divider
                    }
                    Label { width: 140; anchors.verticalCenter: parent.verticalCenter; text: tokenRow.modelData }
                    HexField {
                        anchors.verticalCenter: parent.verticalCenter
                        token: tokenRow.modelData
                    }
                }
            }
        }

        Row {
            spacing: Theme.spacing.m
            SearchField {
                id: saveName
                width: 280
                leftPadding: Theme.spacing.m
                placeholderText: qsTr("Name for your theme")
                background: Rectangle { radius: Theme.radius.m; color: Theme.surface; border.color: Theme.divider }
                onSubmitted: (name) => ThemeManager.saveAs(name)
            }
            Button { text: qsTr("Save as theme"); onClicked: ThemeManager.saveAs(saveName.text) }
            Button { variant: "text"; text: qsTr("Reset to Default Dark"); onClicked: ThemeManager.apply("builtin:default") }
        }
    }
}
