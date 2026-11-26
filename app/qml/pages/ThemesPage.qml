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
                    onClicked: ThemeManager.apply(modelData.id)
                    background: Rectangle {
                        radius: Theme.radius.l
                        color: tile.modelData.colors.background
                        border.width: tile.current ? 2 : 1
                        border.color: tile.current ? Theme.accent : Theme.divider
                        FocusRing { visible: tile.visualFocus; radius: Theme.radius.l + 2 }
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
                        Text { text: tile.modelData.name; color: tile.modelData.colors.textPrimary; font.family: Theme.fontFamily; font.pixelSize: Theme.font.body; font.weight: Font.DemiBold }
                        Text {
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
