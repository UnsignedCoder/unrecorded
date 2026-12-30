import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Segmented buttons (14.5.4): two to five exclusive options in one outlined pill ("Song /
// Video", "List / Grid"). The pill is 40 dp high; every segment's touch area is the full row
// (at least 48 dp). The selected one is filled with a check. Announced as radio buttons.
Item {
    id: root
    /** Segment labels. */
    property var model: []
    property int currentIndex: 0
    /** Accessible name of the group. */
    property string name: ""
    signal activated(int index)

    readonly property real pillHeight: Math.max(MTokens.buttonHeight, height - 8)

    // From the tokens, not from the segments (they take their size from this item: a loop).
    implicitWidth: model.length * 96
    implicitHeight: Math.max(MTokens.touchTarget, Math.max(MTokens.buttonHeight, MTokens.lineHeight("label") + 2 * MTokens.space.s) + 8)
    Accessible.role: Accessible.Grouping
    Accessible.name: name

    Rectangle {
        id: outline
        anchors.centerIn: parent
        width: parent.width
        height: root.pillHeight
        radius: height / 2
        color: "transparent"
        border.width: 1
        border.color: Theme.divider
        z: 1
    }
    Row {
        id: segments
        anchors.fill: parent
        Repeater {
            model: root.model
            delegate: T.AbstractButton {
                id: seg
                required property int index
                required property string modelData
                readonly property bool selected: index === root.currentIndex
                readonly property bool first: index === 0
                readonly property bool last: index === root.model.length - 1
                width: root.width / Math.max(1, root.model.length)
                height: root.height
                implicitWidth: label.implicitWidth + 2 * MTokens.space.xl + (selected ? 22 : 0)
                implicitHeight: Math.max(MTokens.buttonHeight, label.implicitHeight + 2 * MTokens.space.s)
                focusPolicy: Qt.StrongFocus
                Accessible.role: Accessible.RadioButton
                Accessible.name: modelData
                Accessible.checkable: true
                Accessible.checked: selected
                Accessible.onPressAction: seg.clicked()
                onClicked: {
                    if (root.currentIndex === index)
                        return
                    root.currentIndex = index
                    MobilePlatform.haptic("toggleOn")
                    root.activated(index)
                }
                background: Item {
                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width
                        height: root.pillHeight
                        topLeftRadius: seg.first ? height / 2 : 0
                        bottomLeftRadius: seg.first ? height / 2 : 0
                        topRightRadius: seg.last ? height / 2 : 0
                        bottomRightRadius: seg.last ? height / 2 : 0
                        color: seg.selected ? Theme.accent : "transparent"
                        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
                        Rectangle { visible: !seg.first; width: 1; height: parent.height; color: Theme.divider }
                        MStateLayer {
                            topLeftRadius: parent.topLeftRadius
                            bottomLeftRadius: parent.bottomLeftRadius
                            topRightRadius: parent.topRightRadius
                            bottomRightRadius: parent.bottomRightRadius
                            pressed: seg.pressed
                            tint: seg.selected ? Theme.accentText : Theme.textPrimary
                        }
                    }
                    FocusRing { anchors.fill: parent; anchors.margins: 2; shown: seg.visualFocus }
                }
                contentItem: Item {
                    Row {
                        anchors.centerIn: parent
                        spacing: MTokens.space.xs
                        Icon {
                            visible: seg.selected
                            name: "check"
                            size: 18
                            color: Theme.accentText
                            anchors.verticalCenter: parent.verticalCenter
                        }
                        MText {
                            id: label
                            role: "label"
                            text: seg.modelData
                            elide: Text.ElideNone
                            color: seg.selected ? Theme.accentText : Theme.textPrimary
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }
                }
            }
        }
    }
}
