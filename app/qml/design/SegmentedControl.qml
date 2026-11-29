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
    /** Bumped whenever the Repeater adds or removes a segment (the highlight re-reads its target). */
    property int itemsRevision: 0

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

    // The sliding highlight under the selected segment. The segment comes from the Repeater,
    // not from `segments.children`: the Row's children also hold the Repeater itself, and in a
    // page built by an asynchronous Loader (every page, ADR-0039) the delegates are incubated
    // one by one, so the child order and timing put the highlight under the wrong segment on a
    // newly opened page (1.0.1). In that build `repeater.count` is already final before the
    // delegates exist, so the binding re-runs on every itemAdded/itemRemoved instead.
    Rectangle {
        id: highlight
        objectName: "segmentHighlight"
        readonly property Item target: control.itemsRevision >= 0 && control.currentIndex >= 0 && control.currentIndex < repeater.count
                                       ? repeater.itemAt(control.currentIndex) : null
        // No slide until the first placement: a page opening shows the pill where it belongs.
        property bool placed: false
        x: 4 + (target ? target.x : 0)
        y: 4
        width: target ? target.width : 0
        height: control.height - 8
        radius: Theme.radius.pill
        color: Theme.textPrimary
        visible: target !== null
        Behavior on x { enabled: highlight.placed; NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
        Behavior on width { enabled: highlight.placed; NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
        Timer {
            // One frame after the Row has laid out the segments; from then on, changes slide.
            running: highlight.target !== null && !highlight.placed
            interval: 0
            onTriggered: highlight.placed = true
        }
    }
    Row {
        id: segments
        x: 4
        anchors.verticalCenter: parent.verticalCenter
        Repeater {
            id: repeater
            model: control.model
            onItemAdded: control.itemsRevision++
            onItemRemoved: control.itemsRevision++
            delegate: T.AbstractButton {
                id: segment
                required property string modelData
                required property int index
                objectName: "segment" + index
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
    FocusRing { shown: control.activeFocus; radius: Theme.radius.pill }
}
