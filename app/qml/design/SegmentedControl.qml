import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Two-to-four way toggle in one pill (search scope: YouTube Music / Your library).
// `model: ["A", "B"]`; `currentIndex` is the selected segment; `activated(index)` on user change.
// Left/Right arrows move the selection when focused.
Rectangle {
    id: control
    property var model: []
    property int currentIndex: 0
    property string accessibleName: ""
    signal activated(int index)

    implicitWidth: segments.implicitWidth + 8
    implicitHeight: 36
    radius: Theme.radius.pill
    color: Theme.surfaceRaised
    activeFocusOnTab: true
    Accessible.role: Accessible.PageTabList
    Accessible.name: accessibleName

    function select(i) {
        if (i < 0 || i >= model.length || i === currentIndex)
            return
        currentIndex = i
        activated(i)
    }
    Keys.onLeftPressed: select(currentIndex - 1)
    Keys.onRightPressed: select(currentIndex + 1)

    // The sliding highlight under the selected segment.
    Rectangle {
        readonly property Item target: segments.children[control.currentIndex] || null
        x: 4 + (target ? target.x : 0)
        y: 4
        width: target ? target.width : 0
        height: control.height - 8
        radius: Theme.radius.pill
        color: Theme.textPrimary
        Behavior on x { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
        Behavior on width { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
    }
    Row {
        id: segments
        x: 4
        anchors.verticalCenter: parent.verticalCenter
        Repeater {
            model: control.model
            delegate: T.AbstractButton {
                id: segment
                required property string modelData
                required property int index
                readonly property bool selected: index === control.currentIndex
                text: modelData
                implicitWidth: label.implicitWidth + Theme.spacing.l * 2
                implicitHeight: control.height - 8
                focusPolicy: Qt.NoFocus
                Accessible.role: Accessible.PageTab
                Accessible.name: text
                Accessible.checked: selected
                onClicked: control.select(index)
                contentItem: Text {
                    id: label
                    textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                    text: segment.text
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    color: segment.selected ? Theme.background : segment.hovered ? Theme.textPrimary : Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.font.body
                    font.weight: segment.selected ? Font.DemiBold : Font.Normal
                    Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
                }
                background: Item {}
            }
        }
    }
    FocusRing { visible: control.activeFocus; radius: Theme.radius.pill }
}
