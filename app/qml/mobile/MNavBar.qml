import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// The navigation bar (14.5.2, compact width): 80 dp plus the gesture inset, three destinations
// with a 64 × 32 indicator pill behind the selected icon. Labels stay unless they would overflow
// at a big font scale; the destination keeps its accessible name either way.
Item {
    id: bar
    /** [{name, label, icon}] */
    property var items: []
    property int currentIndex: 0
    property real bottomInset: 0
    signal selected(int index)

    /** Labels hide only when they'd overflow the 80 dp bar (a very large font scale). */
    readonly property bool labelsFit: 12 + MTokens.navIndicatorHeight + 4 + MTokens.lineHeight("navLabel") <= MTokens.navBarHeight - 2
    implicitHeight: MTokens.navBarHeight + bottomInset
    Accessible.role: Accessible.PageTabList
    Accessible.name: qsTr("Navigation")

    // The bar's colour runs under the gesture area; no shadow (MOBILE_UX.md "Brand and themes").
    Rectangle {
        anchors.fill: parent
        color: Theme.surface
        Rectangle { width: parent.width; height: 1; color: Theme.hairline }
    }
    Row {
        id: row
        width: parent.width
        height: MTokens.navBarHeight
        Repeater {
            model: bar.items
            delegate: T.AbstractButton {
                id: dest
                required property int index
                required property var modelData
                readonly property bool active: index === bar.currentIndex
                objectName: "navBar_" + modelData.name
                width: row.width / Math.max(1, bar.items.length)
                height: row.height
                focusPolicy: Qt.StrongFocus
                Accessible.role: Accessible.PageTab
                Accessible.name: modelData.label
                Accessible.selectable: true
                Accessible.selected: active
                Accessible.onPressAction: dest.clicked()
                onClicked: bar.selected(index)
                contentItem: Item {
                    Rectangle {
                        id: pill
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: bar.labelsFit ? 12 : (parent.height - height) / 2
                        width: dest.active ? MTokens.navIndicatorWidth : MTokens.navIndicatorWidth * 0.5
                        height: MTokens.navIndicatorHeight
                        radius: height / 2
                        color: Theme.accent
                        opacity: dest.active ? 1 : 0
                        Behavior on width { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.emphasizedDecelerate } }
                        Behavior on opacity { NumberAnimation { duration: Theme.motion.fast } }
                    }
                    Rectangle {
                        anchors.centerIn: pill
                        width: MTokens.navIndicatorWidth
                        height: MTokens.navIndicatorHeight
                        radius: height / 2
                        visible: !dest.active
                        color: Theme.textPrimary
                        opacity: dest.pressed ? MTokens.pressedOpacity : 0
                    }
                    Icon {
                        anchors.centerIn: pill
                        name: dest.modelData.icon
                        size: MTokens.icon
                        color: dest.active ? Theme.accentText : Theme.textSecondary
                    }
                    MText {
                        visible: bar.labelsFit
                        anchors.top: pill.bottom
                        anchors.topMargin: 4
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: parent.width - 8
                        horizontalAlignment: Text.AlignHCenter
                        role: "navLabel"
                        font.weight: dest.active ? Font.DemiBold : Font.Medium
                        text: dest.modelData.label
                        color: dest.active ? Theme.textPrimary : Theme.textSecondary
                    }
                }
                background: FocusRing { anchors.margins: 4; shown: dest.visualFocus }
            }
        }
    }
}
