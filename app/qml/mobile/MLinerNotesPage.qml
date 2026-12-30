import QtQuick
import YtmDesktop

// Liner Notes on the phone (14.6.6, ADR-0262): the year-in-review story from local stats, one
// card at a time in a horizontal pager (swipe, or the Previous / Next buttons and TalkBack
// actions), with the year switcher above and Share below. The cards are the desktop's
// (LinerNotesCard, 360 × 640 units, scaled to fit), so a shared image looks the same from either.
// No AI paragraph on the phone: the assistant isn't there (ADR-0262), and a "narrative" card
// from a desktop-synced story is left out. Loading shows a skeleton card, a failure the retry
// pattern (MErrorState, 14.6.8). In landscape the card takes the full height on the left and the
// year, dots and buttons sit beside it, so the card doesn't shrink to a stamp.
//
// `route.props.fixture` (tests, the preview) replaces the model with one of the same shape:
// year, cards, empty, loading, error, load(year), shareTitle(i).
MPage {
    id: page
    readonly property var props: route.props || {}
    title: props.title || qsTr("Liner Notes")
    flickable: null

    readonly property var notes: props.fixture || ownModel.item
    readonly property var cards: notes ? notes.cards.filter(c => c.kind !== "narrative") : []
    readonly property int thisYear: new Date().getFullYear()

    Loader {
        id: ownModel
        active: !page.props.fixture
        sourceComponent: LinerNotesModel { Component.onCompleted: load(0) }
    }
    ShareCardRenderer {
        id: renderer
        onFinished: (action, ok, message) => { if (message !== "") page.toast(message, "", null) }
    }

    /** Landscape: the card on the left, the rest beside it. */
    readonly property bool wide: width > height * 1.2
    readonly property real sideWidth: width - pager.width

    function step(by) {
        pager.currentIndex = Math.max(0, Math.min(page.cards.length - 1, pager.currentIndex + by))
    }

    Column {
        id: top
        x: page.wide ? pager.width : 0
        width: page.wide ? page.sideWidth : parent.width
        topPadding: MTokens.space.s
        Item {
            width: parent.width
            height: MTokens.touchTarget
            Row {
                anchors.centerIn: parent
                spacing: MTokens.space.s
                MIconButton {
                    objectName: "linerPrevYear"
                    iconName: "chevron-left"
                    text: qsTr("Previous year")
                    onClicked: page.notes.load(page.notes.year - 1)
                }
                MText {
                    objectName: "linerYear"
                    anchors.verticalCenter: parent.verticalCenter
                    role: "title"
                    text: page.notes && page.notes.year > 0 ? String(page.notes.year) : ""
                    Accessible.role: Accessible.Heading
                    Accessible.name: qsTr("Liner Notes %1").arg(text)
                    Accessible.ignored: false
                }
                MIconButton {
                    objectName: "linerNextYear"
                    iconName: "chevron-right"
                    text: qsTr("Next year")
                    enabled: page.notes && page.notes.year < page.thisYear
                    onClicked: page.notes.load(page.notes.year + 1)
                }
            }
        }
        MText {
            width: parent.width
            leftPadding: page.sideMargin
            rightPadding: page.sideMargin
            horizontalAlignment: Text.AlignHCenter
            role: "caption"
            secondary: true
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            text: qsTr("Made on this phone from what you played in Unrecorded. Imported YouTube Music history isn't counted.")
        }
    }

    readonly property bool hasCards: notes !== null && notes !== undefined && !notes.loading && notes.error === "" && cards.length > 0

    ListView {
        id: pager
        objectName: "linerPager"
        y: page.wide ? MTokens.space.s : top.height + MTokens.space.m
        width: page.wide ? Math.min(parent.width / 2, (parent.height - page.bottomClearance - MTokens.space.s) * 360 / 640 + 2 * page.sideMargin) : parent.width
        height: page.wide ? parent.height - page.bottomClearance - y : dots.y - MTokens.space.s - y
        visible: page.hasCards
        orientation: ListView.Horizontal
        snapMode: ListView.SnapOneItem
        highlightRangeMode: ListView.StrictlyEnforceRange
        highlightMoveDuration: Theme.motion.normal
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        model: page.hasCards ? page.cards : []
        keyNavigationEnabled: true
        focus: true
        Accessible.role: Accessible.List
        Accessible.name: qsTr("Liner Notes, card %1 of %2").arg(currentIndex + 1).arg(count)
        /** Swipe has buttons and TalkBack actions too (ADR-0283). */
        readonly property var a11yActions: [
            { name: qsTr("Next card"), run: () => page.step(1) },
            { name: qsTr("Previous card"), run: () => page.step(-1) }
        ]
        delegate: Item {
            id: slot
            required property var modelData
            required property int index
            width: pager.width
            height: pager.height
            readonly property bool current: ListView.isCurrentItem
            property alias cardItem: storyCard
            LinerNotesCard {
                id: storyCard
                anchors.centerIn: parent
                scale: Math.min((slot.width - 2 * page.sideMargin) / 360, slot.height / 640)
                card: slot.modelData
                index: slot.index
                year: String(page.notes.year)
                shown: slot.current
            }
        }
        readonly property Item currentCard: currentItem ? currentItem.cardItem : null
    }
    Row {
        id: dots
        x: page.wide ? pager.width + (page.sideWidth - width) / 2 : (parent.width - width) / 2
        y: page.wide ? top.height + MTokens.space.m : actions.y - MTokens.space.s - height
        spacing: 6
        visible: page.hasCards
        Accessible.ignored: true
        Repeater {
            model: page.hasCards ? page.cards.length : 0
            delegate: Rectangle {
                required property int index
                width: index === pager.currentIndex ? 16 : 6
                height: 6
                radius: 3
                color: index === pager.currentIndex ? Theme.accent : Theme.textDisabled
                Behavior on width { NumberAnimation { duration: Theme.motion.fast } }
            }
        }
    }
    Row {
        id: actions
        x: page.wide ? pager.width + (page.sideWidth - width) / 2 : (parent.width - width) / 2
        y: page.wide ? dots.y + dots.height + MTokens.space.s : parent.height - page.bottomClearance - height
        spacing: MTokens.space.s
        visible: page.hasCards
        MIconButton {
            objectName: "linerPrevCard"
            iconName: "chevron-left"
            text: qsTr("Previous card")
            enabled: pager.currentIndex > 0
            onClicked: page.step(-1)
        }
        MButton {
            objectName: "linerShare"
            anchors.verticalCenter: parent.verticalCenter
            variant: "filled"
            iconName: "share"
            text: qsTr("Share")
            enabled: !renderer.busy && pager.currentCard !== null
            onClicked: renderer.share(pager.currentCard, page.notes.shareTitle(pager.currentIndex), qsTr("Liner Notes %1").arg(page.notes.year))
        }
        MIconButton {
            objectName: "linerNextCard"
            iconName: "chevron-right"
            text: qsTr("Next card")
            enabled: pager.currentIndex < pager.count - 1
            onClicked: page.step(1)
        }
    }

    // Loading: a skeleton card in the card's own shape.
    Skeleton {
        objectName: "linerSkeleton"
        visible: page.notes !== null && page.notes !== undefined && page.notes.loading
        x: pager.x + (pager.width - width) / 2
        y: pager.y
        readonly property real fit: Math.min((pager.width - 2 * page.sideMargin) / 360, (page.wide ? pager.height : page.height - top.height - page.bottomClearance - MTokens.touchTarget * 2) / 640)
        width: 360 * Math.max(0.2, fit)
        height: 640 * Math.max(0.2, fit)
        radius: MTokens.radius.l
    }
    MErrorState {
        objectName: "linerError"
        anchors.centerIn: parent
        visible: page.notes !== null && page.notes !== undefined && !page.notes.loading && page.notes.error !== ""
        text: qsTr("Liner Notes aren't available")
        detail: page.notes ? page.notes.error : ""
        onRetry: page.notes.load(page.notes.year)
    }
    Column {
        objectName: "linerEmpty"
        anchors.centerIn: parent
        visible: page.notes !== null && page.notes !== undefined && !page.notes.loading && page.notes.error === "" && page.cards.length === 0
        width: Math.min(parent.width - 2 * MTokens.space.xl, 420)
        spacing: MTokens.space.s
        Icon { anchors.horizontalCenter: parent.horizontalCenter; name: "liner-notes"; size: 32; color: Theme.textSecondary }
        MText {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            role: "titleSmall"
            text: page.notes ? qsTr("Nothing played in %1").arg(page.notes.year) : ""
            wrapMode: Text.Wrap
            Accessible.role: Accessible.StaticText
            Accessible.name: text
            Accessible.ignored: false
        }
        MText {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            role: "body"
            secondary: true
            text: qsTr("Play some music and your story for the year builds up here.")
            wrapMode: Text.Wrap
        }
    }
}
