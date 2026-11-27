import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Text button (optionally with a leading icon). `variant`: "filled" (accent), "tonal" (raised
// surface), "text" (no background). Keyboard: Space/Enter; visible focus ring for Tab users.
T.Button {
    id: control
    property string variant: "filled"
    property string iconName: ""

    implicitWidth: Math.max(64, implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: 36
    leftPadding: iconName !== "" ? Theme.spacing.m : Theme.spacing.l
    rightPadding: Theme.spacing.l
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.body
    font.weight: Font.DemiBold
    focusPolicy: Qt.StrongFocus
    // Enter/Return activate like Space (Qt Quick only maps Space on Windows), plan 9.8.
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    Accessible.name: text
    // Press feedback (ADR-0150): a quick dip, back on release. Scale only (no relayout).
    scale: down ? 0.97 : 1.0
    Behavior on scale { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }

    readonly property color foreground: !enabled ? Theme.textDisabled : variant === "filled" ? Theme.accentText
                                                                       : variant === "text" ? Theme.accent : Theme.textPrimary

    contentItem: Row {
        spacing: Theme.spacing.s
        Icon {
            visible: control.iconName !== ""
            name: control.iconName
            size: 18
            color: control.foreground
            anchors.verticalCenter: parent.verticalCenter
        }
        Text {
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            text: control.text
            font: control.font
            color: control.foreground
            anchors.verticalCenter: parent.verticalCenter
        }
    }

    background: Rectangle {
        radius: Theme.radius.pill
        color: control.variant === "filled" ? (control.enabled ? Theme.accent : Theme.surfaceRaised)
             : control.variant === "tonal" ? Theme.surfaceRaised : "transparent"
        Rectangle { // hover/press state layer
            anchors.fill: parent
            radius: parent.radius
            color: control.down ? Theme.pressed : control.hovered ? Theme.hover : "transparent"
            Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        }
        FocusRing { shown: control.activeFocus; radius: parent.radius }
    }
}
