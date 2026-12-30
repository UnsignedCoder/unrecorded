import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// The navigation rail (14.5.2, medium width and up): 80 dp on the left, the destinations
// stacked from the top (below the status bar), the avatar at the bottom of the rail's reach.
Item {
    id: rail
    property var items: []
    property int currentIndex: 0
    property real topInset: 0
    property real leftInset: 0
    property real bottomInset: 0
    signal selected(int index)

    implicitWidth: MTokens.railWidth + leftInset
    Accessible.role: Accessible.PageTabList
    Accessible.name: qsTr("Navigation")

    Rectangle {
        anchors.fill: parent
        color: Theme.surface
        Rectangle { anchors.right: parent.right; width: 1; height: parent.height; color: Theme.hairline }
    }
    Column {
        x: rail.leftInset
        y: rail.topInset + MTokens.topAppBarHeight + MTokens.space.s
        width: MTokens.railWidth
        spacing: MTokens.space.m
        Repeater {
            model: rail.items
            delegate: T.AbstractButton {
                id: dest
                required property int index
                required property var modelData
                readonly property bool active: index === rail.currentIndex
                objectName: "navRail_" + modelData.name
                width: MTokens.railWidth
                height: Math.max(56, pill.height + 4 + label.implicitHeight + 8)
                focusPolicy: Qt.StrongFocus
                Accessible.role: Accessible.PageTab
                Accessible.name: modelData.label
                Accessible.selectable: true
                Accessible.selected: active
                Accessible.onPressAction: dest.clicked()
                onClicked: rail.selected(index)
                contentItem: Item {
                    Rectangle {
                        id: pill
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 4
                        width: MTokens.navIndicatorWidth - 8
                        height: MTokens.navIndicatorHeight
                        radius: height / 2
                        color: dest.active ? Theme.accent : Theme.textPrimary
                        opacity: dest.active ? 1 : (dest.pressed ? MTokens.pressedOpacity : 0)
                        Behavior on opacity { NumberAnimation { duration: Theme.motion.fast } }
                    }
                    Icon {
                        anchors.centerIn: pill
                        name: dest.modelData.icon
                        size: MTokens.icon
                        color: dest.active ? Theme.accentText : Theme.textSecondary
                    }
                    MText {
                        id: label
                        anchors.top: pill.bottom
                        anchors.topMargin: 4
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        role: "navLabel"
                        text: dest.modelData.label
                        color: dest.active ? Theme.textPrimary : Theme.textSecondary
                    }
                }
                background: FocusRing { anchors.margins: 2; shown: dest.visualFocus }
            }
        }
    }
}
