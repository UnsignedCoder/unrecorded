import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// One sidebar entry: optional icon, label, optional second line; highlighted when selected.
T.ItemDelegate {
    id: control
    property string iconName: ""
    property string secondaryText: ""
    property bool selected: false

    implicitHeight: secondaryText !== "" ? 52 : 44
    leftPadding: Theme.spacing.m
    rightPadding: Theme.spacing.m
    focusPolicy: rovingFocus ? Qt.ClickFocus : Qt.StrongFocus
    /** Inside the playlists ListView, which is the Tab stop and moves with Up/Down (9.8). */
    property bool rovingFocus: false
    /** Up/Down step through the sidebar's entries (the focus chain) when not roving. */
    function stepFocus(forward) {
        const next = nextItemInFocusChain(forward)
        if (next && next !== control)
            next.forceActiveFocus(forward ? Qt.TabFocusReason : Qt.BacktabFocusReason)
    }
    Keys.onUpPressed: (event) => { if (rovingFocus) { event.accepted = false; return } stepFocus(false) }
    Keys.onDownPressed: (event) => { if (rovingFocus) { event.accepted = false; return } stepFocus(true) }
    // Enter/Return activate like Space (Qt Quick only maps Space on Windows), plan 9.8.
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    Accessible.name: text
    Accessible.role: Accessible.PageTab
    Accessible.selected: selected

    contentItem: Row {
        spacing: Theme.spacing.l
        Icon {
            visible: control.iconName !== ""
            name: control.iconName
            size: 22
            color: control.selected ? Theme.textPrimary : Theme.textSecondary
            anchors.verticalCenter: parent.verticalCenter
        }
        Column {
            anchors.verticalCenter: parent.verticalCenter
            width: control.availableWidth - (control.iconName !== "" ? 22 + Theme.spacing.l : 0)
            Label {
                width: parent.width
                text: control.text
                role: control.iconName !== "" ? "title" : "body"
                color: control.selected ? Theme.textPrimary : Theme.textSecondary
            }
            Label {
                width: parent.width
                visible: control.secondaryText !== ""
                text: control.secondaryText
                role: "caption"
                secondary: true
            }
        }
    }
    background: Rectangle {
        radius: Theme.radius.m
        color: control.selected ? Theme.pressed : control.hovered ? Theme.hover : "transparent"
        FocusRing { shown: control.activeFocus; radius: Theme.radius.m + 2 }
    }
}
