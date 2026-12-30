import QtQuick
import YtmDesktop

// A modal bottom sheet (14.5.4, MOBILE_UX.md "Queue (bottom sheet)"): 28 dp top corners, a drag
// handle in a 48 dp touch area, at most 640 dp wide (centred on larger windows). It opens at
// half height (or its content's height when that is less); dragging the handle up expands it
// to full height, dragging down, Back, the scrim or the handle button dismiss it. Focus moves
// into the sheet when it opens and back to `returnFocusTo` when it closes.
//
// Put it in the shell's overlay layer (it fills its parent). Children go into the content
// column; a list that scrolls sets `fillsHeight` and anchors to `contentArea`.
FocusScope {
    id: sheet
    /** Accessible name ("Up next", the track's title). */
    property string title: ""
    /** "half" or "full" while open. */
    property string detent: "half"
    /** Opens at full height (the content needs it, or the window is short: landscape). */
    property bool startFull: false
    /** The sheet's content wants every pixel it can get (a list), rather than its own height. */
    property bool fillsHeight: false
    /** Top edge of the full detent: below the status bar. */
    property real topInset: 0
    /** Bottom system inset (the gesture bar): content keeps clear of it. */
    property real bottomInset: 0
    /** The item that gets focus back on close (the ⋮ or row that opened the sheet). */
    property Item returnFocusTo: null
    /** Content items. */
    default property alias content: contentColumn.data
    readonly property alias contentArea: contentColumn
    /** Predictive back (0 to 1): the sheet follows the gesture down. */
    property real backProgress: 0

    readonly property bool opened: state === "open"
    readonly property real maxWidth: MTokens.sheetMaxWidth
    readonly property real headerHeight: MTokens.touchTarget
    readonly property real naturalHeight: headerHeight + contentColumn.implicitHeight + bottomInset + MTokens.space.s
    readonly property real fullY: topInset + MTokens.space.s
    readonly property real halfY: Math.max(fullY, height - (fillsHeight ? height * 0.55 : Math.min(height * 0.55, naturalHeight)))
    /** True when half height already shows everything: no full detent. */
    readonly property bool fitsAtHalf: !fillsHeight && naturalHeight <= height * 0.55
    /** The full detent's top: the top of the window for a list, else just enough for the content. */
    readonly property real fullTop: fillsHeight ? fullY : Math.max(fullY, height - naturalHeight)
    readonly property real restY: detent === "full" ? fullTop : halfY
    property real dragOffset: 0
    property bool dragging: false
    /** False until the first open(): a sheet that is only being laid out (its parent or size
     *  changing) must not slide, or its panel would sweep over the page and swallow taps. */
    property bool everOpened: false

    signal closed()

    function open(origin) {
        returnFocusTo = origin || null
        everOpened = true
        detent = startFull || height < MTokens.compactMaxHeight ? "full" : "half"
        dragOffset = 0
        state = "open"
        MOverlays.push(sheet)
        Qt.callLater(() => {
            if (!sheet.opened)
                return // closed again in the same turn: focus has gone back already
            const first = panel.nextItemInFocusChain(true)
            if (first)
                first.forceActiveFocus(Qt.PopupFocusReason)
            else
                panel.forceActiveFocus(Qt.PopupFocusReason)
        })
    }
    function dismiss() {
        if (!opened)
            return
        state = ""
        dragOffset = 0
        backProgress = 0
        MOverlays.remove(sheet)
        if (returnFocusTo && returnFocusTo.visible)
            returnFocusTo.forceActiveFocus(Qt.OtherFocusReason)
        closed()
    }
    function expand() {
        if (!fitsAtHalf)
            detent = "full"
    }
    function collapse() {
        if (detent === "full")
            detent = "half"
        else
            dismiss()
    }
    /** A handle drag ended: settle by distance and speed (MTokens.completeFraction, flingVelocity). */
    function settle(velocity) {
        const travelled = dragOffset
        dragging = false
        if (velocity > MTokens.flingVelocity || travelled > (height - restY) * MTokens.completeFraction) {
            dragOffset = 0
            // From full height a drag or fling goes to half, unless it already went well past it.
            if (detent === "full" && !fitsAtHalf && restY + travelled < halfY + (height - halfY) * MTokens.completeFraction)
                detent = "half"
            else
                dismiss()
        } else if (velocity < -MTokens.flingVelocity || -travelled > (height - restY) * MTokens.completeFraction) {
            dragOffset = 0
            expand()
        } else {
            dragOffset = 0
        }
    }

    anchors.fill: parent
    // Not remove(this): touching an object mid-destruction from JS asserts; prune once it's gone.
    Component.onDestruction: if (opened) Qt.callLater(MOverlays.prune)
    visible: opened || slide.running || panel.y < height
    z: 100
    Keys.onEscapePressed: event => { sheet.dismiss(); event.accepted = true }

    // Scrim: tap to dismiss. Hidden from TalkBack (the handle button and Back dismiss).
    Rectangle {
        id: scrim
        anchors.fill: parent
        color: Theme.overlay
        opacity: sheet.opened ? Math.max(0, 0.6 * (1 - sheet.dragOffset / Math.max(1, sheet.height - sheet.restY)) * (1 - sheet.backProgress * 0.5)) : 0
        Behavior on opacity { enabled: !sheet.dragging; NumberAnimation { duration: Theme.motion.normal } }
        Accessible.ignored: true
        MouseArea {
            anchors.fill: parent
            enabled: sheet.opened
            onClicked: sheet.dismiss()
        }
    }

    Rectangle {
        id: panel
        objectName: "sheetPanel"
        width: Math.min(sheet.width, sheet.maxWidth)
        x: (sheet.width - width) / 2
        y: sheet.opened ? sheet.restY + Math.max(sheet.fullY - sheet.restY, sheet.dragOffset) + sheet.backProgress * 64 : sheet.height
        height: sheet.height - Math.min(y, sheet.restY) + MTokens.sheetRadius
        topLeftRadius: MTokens.sheetRadius
        topRightRadius: MTokens.sheetRadius
        color: Theme.surfaceRaised
        focus: true
        activeFocusOnTab: false
        Accessible.role: Accessible.Dialog
        Accessible.name: sheet.title
        Behavior on y {
            id: slideBehavior
            enabled: !sheet.dragging && sheet.everOpened
            NumberAnimation {
                id: slide
                duration: Theme.motion.panel
                easing.type: Easing.BezierSpline
                easing.bezierCurve: sheet.opened ? MTokens.emphasizedDecelerate : MTokens.emphasizedAccelerate
            }
        }
        // Swallow taps that miss the content, so they don't reach the scrim.
        MouseArea { anchors.fill: parent }

        Item {
            id: header
            width: parent.width
            height: sheet.headerHeight
            // The handle: a 48 dp button (TalkBack: expand / collapse) that is also the drag area.
            Item {
                id: handle
                objectName: "sheetHandle"
                anchors.centerIn: parent
                width: Math.max(MTokens.touchTarget, parent.width * 0.4)
                height: MTokens.touchTarget
                activeFocusOnTab: true
                Accessible.role: Accessible.Button
                Accessible.name: sheet.detent === "full" || sheet.fitsAtHalf ? qsTr("Close sheet") : qsTr("Expand sheet")
                Accessible.onPressAction: handle.activate()
                Keys.onReturnPressed: handle.activate()
                Keys.onSpacePressed: handle.activate()
                function activate() {
                    if (sheet.detent === "half" && !sheet.fitsAtHalf)
                        sheet.expand()
                    else
                        sheet.collapse()
                }
                Rectangle {
                    anchors.centerIn: parent
                    width: MTokens.handleWidth
                    height: MTokens.handleHeight
                    radius: height / 2
                    color: Theme.textSecondary
                    opacity: 0.6
                }
                FocusRing { shown: handle.activeFocus; radius: 12 }
                TapHandler { onTapped: handle.activate() }
            }
            DragHandler {
                id: drag
                target: null
                yAxis.enabled: true
                xAxis.enabled: false
                dragThreshold: MTokens.dragThreshold
                onActiveChanged: {
                    if (active) {
                        sheet.dragging = true
                    } else {
                        sheet.settle(dragSpeed.velocity())
                    }
                }
                onTranslationChanged: if (active) { sheet.dragOffset = translation.y; dragSpeed.sample(translation.y) }
            }
            MVelocity { id: dragSpeed }
        }
        Item {
            id: body
            anchors.top: header.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            height: sheet.height - panel.y - header.height - sheet.bottomInset
            clip: true
            Column {
                id: contentColumn
                width: parent.width
                height: sheet.fillsHeight ? parent.height : implicitHeight
            }
        }
    }
}
