import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Drop-down choice. `model` is [{value, label}]; bind `currentValue` via `selectedValue` and
// listen to `picked(value)` (emitted only on user choice, so bindings to settings never loop).
T.ComboBox {
    id: control
    property var selectedValue
    signal picked(var value)

    textRole: "label"
    valueRole: "value"
    implicitWidth: 260
    implicitHeight: 36
    leftPadding: Theme.spacing.m
    rightPadding: 36
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.body
    focusPolicy: Qt.StrongFocus
    /** Accessible name when the visible label sits outside the control (a settings row's title), 9.8. */
    property string accessibleName: ""
    Accessible.name: accessibleName !== "" ? accessibleName : displayText
    // Assigned, not bound: ComboBox writes currentIndex itself on a pick, which would break a binding.
    function syncIndex() {
        const items = model || []
        let found = -1
        for (let i = 0; i < items.length; ++i) {
            if (items[i].value === selectedValue) { found = i; break }
        }
        currentIndex = found
    }
    onSelectedValueChanged: syncIndex()
    onModelChanged: syncIndex()
    Component.onCompleted: syncIndex()
    onActivated: (index) => picked(model[index].value)

    contentItem: Text {
        textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
        text: control.displayText
        font: control.font
        color: control.enabled ? Theme.textPrimary : Theme.textDisabled
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    indicator: Icon {
        x: control.width - width - Theme.spacing.s
        anchors.verticalCenter: parent.verticalCenter
        name: "chevron-down"
        size: 18
        color: Theme.textSecondary
    }
    background: Rectangle {
        radius: Theme.radius.m
        color: control.hovered ? Theme.hover : Theme.surfaceRaised
        border.color: Theme.divider
        FocusRing { shown: control.activeFocus; radius: Theme.radius.m + 2 }
    }
    delegate: T.ItemDelegate {
        id: entry
        required property var modelData
        required property int index
        width: control.width
        implicitHeight: 34
        leftPadding: Theme.spacing.m
        highlighted: control.highlightedIndex === index
        Accessible.name: modelData.label
        contentItem: Text {
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            text: entry.modelData.label
            font: control.font
            color: control.currentIndex === entry.index ? Theme.accent : Theme.textPrimary
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        background: Rectangle { radius: Theme.radius.s; color: entry.highlighted ? Theme.hover : "transparent" }
    }
    popup: T.Popup {
        y: control.height + 4
        width: control.width
        implicitHeight: Math.min(contentItem.implicitHeight + 8, 320)
        padding: 4
        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: control.popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
            boundsBehavior: Flickable.StopAtBounds
        }
        background: Rectangle { radius: Theme.radius.m; color: Theme.surfaceRaised; border.color: Theme.divider }
    }
}
