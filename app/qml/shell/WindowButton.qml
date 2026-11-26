import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Caption button (minimise / maximise / close): 46×56 like Windows', close hovers red.
T.Button {
    id: control
    property string iconName
    property string toolTip
    property bool danger: false
    /** Hover/press driven from outside (the maximise button lives in the non-client area). */
    property bool forcedHover: false
    property bool forcedDown: false
    readonly property bool lit: hovered || forcedHover
    readonly property bool pushed: down || forcedDown

    implicitWidth: 46
    implicitHeight: 56
    focusPolicy: Qt.TabFocus
    // Enter/Return activate like Space (Qt Quick only maps Space on Windows), plan 9.8.
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    Accessible.name: toolTip

    contentItem: Item {
        Icon {
            anchors.centerIn: parent
            name: control.iconName
            size: 18
            color: control.danger && control.lit ? "#ffffff" : Theme.textPrimary
        }
    }
    background: Rectangle {
        color: control.danger && control.lit ? (control.pushed ? "#a3262a" : "#c42b1c")
             : control.pushed ? Theme.pressed : control.lit ? Theme.hover : "transparent"
        FocusRing { shown: control.activeFocus; radius: 0 }
    }
}
