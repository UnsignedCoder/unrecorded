import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Underlined tab bar (Library: Playlists / Songs / Albums / Artists; Now Playing: Up next / Lyrics / Related).
// Give it `model: ["Playlists", "Albums", ...]` and `initialIndex`; read the selected tab from
// `selectedIndex`. The underline slides to the selected tab (Theme.motion.normal, ADR-0150).
//
// ADR-0188: a page built by an asynchronous Loader (Main.qml, ADR-0039) incubates the tab
// buttons last to first. T.Container makes the first button that exists current and then keeps
// that *button* current as the others are inserted before it, so the bar ended up on its last
// tab (Library opened on Subscriptions). The bar therefore selects `initialIndex` itself once
// every button exists, and `selectedIndex` reports `initialIndex` until then, so nothing bound
// to it sees the intermediate indexes.
T.TabBar {
    id: control
    property var model: []
    /** The tab selected when the bar is created. */
    property int initialIndex: 0
    /** True once every tab button exists and `initialIndex` was applied. */
    property bool populated: false
    /** The selected tab: `initialIndex` while the buttons are still being created, then `currentIndex`. */
    readonly property int selectedIndex: populated ? currentIndex : initialIndex
    implicitHeight: 44
    spacing: Theme.spacing.l

    // While the bar settles, the Container may still move the last button into place and carry
    // the selection with it (QQuickContainerPrivate::moveItem): the pick is held until the event
    // loop comes back, then the underline is laid out without sliding.
    property int pinnedIndex: -1
    function settle() {
        if (populated || pinnedIndex >= 0 || count === 0 || count < (model ? model.length : 0))
            return
        pinnedIndex = Math.max(0, Math.min(initialIndex, count - 1))
        currentIndex = pinnedIndex
        for (let i = 0; i < count; ++i) {
            if (itemAt(i).index !== i) {
                unpin.start() // a button is still out of place
                return
            }
        }
        finishSettling() // built in one go (a synchronous page): nothing left to move
    }
    function finishSettling() {
        currentIndex = pinnedIndex
        contentItem.forceLayout()
        populated = true
    }
    onCountChanged: settle()
    onCurrentIndexChanged: if (!populated && pinnedIndex >= 0 && currentIndex !== pinnedIndex) currentIndex = pinnedIndex
    Component.onCompleted: settle()
    Timer {
        id: unpin
        interval: 0
        onTriggered: control.finishSettling()
    }

    Repeater {
        model: control.model
        delegate: T.TabButton {
            id: tab
            required property string modelData
            required property int index
            text: modelData
            implicitWidth: label.implicitWidth + Theme.spacing.s
            implicitHeight: control.implicitHeight
            focusPolicy: Qt.StrongFocus
            Accessible.name: text
            contentItem: Text {
                textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                id: label
                text: tab.text
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                color: tab.checked ? Theme.textPrimary : Theme.textSecondary
                Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.body
                font.weight: tab.checked ? Font.DemiBold : Font.Normal
            }
            background: Item {
                FocusRing { shown: tab.activeFocus }
            }
        }
    }
    contentItem: ListView {
        model: control.contentModel
        currentIndex: control.currentIndex
        spacing: control.spacing
        orientation: ListView.Horizontal
        boundsBehavior: Flickable.StopAtBounds
        interactive: false
        // One underline that slides between tabs (instead of one per tab popping on and off).
        highlightFollowsCurrentItem: true
        highlightMoveVelocity: -1
        highlightResizeVelocity: -1
        highlightMoveDuration: control.populated ? Theme.motion.normal : 0
        highlightResizeDuration: control.populated ? Theme.motion.normal : 0
        highlight: Item {
            z: 2
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 2
                radius: 1
                color: Theme.textPrimary
            }
        }
    }
    background: Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: Theme.divider
    }
}
