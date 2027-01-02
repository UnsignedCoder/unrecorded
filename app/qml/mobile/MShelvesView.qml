import QtQuick
import YtmDesktop

// The scrolling list of a ShelfPageModel on the phone (14.6.1, ADR-0301): Home, Explore inside
// Search, mood and "More" pages, charts and search results. The desktop's rules, unchanged:
//   - cached first (ADR-0180 to ADR-0182): the model shows its cached copy at once and a
//     background refresh arrives as a diff; shelves fade in, out and slide (Theme.motion.list,
//     so reduced motion makes it instant). Skeletons only for a page never seen.
//   - continuations: the next shelves load when the end is within a screen; a fetch that added
//     nothing stops the automatic fetch (no request loops)
//   - a failed first load shows the message and Try again; a failed refresh keeps the page quiet
//   - pull to refresh (`refreshable`), also as a TalkBack action and from `refresh()`
// `lead` goes above the shelves (mood chips, the top result). The end keeps `bottomClearance`
// free so the last shelf clears the mini player.
Item {
    id: root
    /** The shelves (ShelfPageModel or ChartsPageModel). */
    required property var source
    property string mode: "browse"
    property real sideMargin: 16
    property string sizeClass: "compact"
    property real bottomClearance: 0
    property bool refreshable: true
    /** Content above the shelves. */
    property Component lead: null
    /** No page yet (nothing to load): no skeleton, no error. */
    property bool idle: false
    readonly property alias list: view
    readonly property alias refresher: puller
    readonly property bool showingSkeleton: source.loading && source.count === 0 && source.error === ""
    readonly property bool failed: source.error !== "" && !source.loading && source.count === 0
    property var a11yActions: refreshable ? puller.a11yActions : []

    signal openCard(var card)
    signal playTracks(var tracks, int index, string context)
    signal menu(var item, Item anchor)
    signal moreClicked(string browseId, string browseParams, string title)
    signal showAllClicked(string title)

    function refresh() { puller.refresh() }

    MPullToRefresh {
        id: puller
        target: root.refreshable ? view : null
        onRefreshRequested: root.source.reload()
    }

    ListView {
        id: view
        objectName: "shelvesList"
        anchors.fill: parent
        model: root.idle ? null : root.source
        spacing: MTokens.space.xl
        topMargin: MTokens.space.s
        bottomMargin: root.bottomClearance
        boundsBehavior: Flickable.StopAtBounds
        cacheBuffer: 800
        Accessible.role: Accessible.List

        add: Transition {
            objectName: "shelfAdd"
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard }
            NumberAnimation { property: "scale"; from: 0.98; to: 1; duration: Theme.motion.list; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard }
        }
        remove: Transition {
            objectName: "shelfRemove"
            NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.list }
        }
        displaced: Transition {
            objectName: "shelfDisplaced"
            NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard }
            NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
        }
        move: Transition {
            objectName: "shelfMove"
            NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard }
            NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
        }

        // Continuations: ask for the next shelves while a screen of content is still left.
        property int countAtLastFetch: -1
        function loadMoreIfNearEnd() {
            if (root.idle || root.source.loading || count === 0 || root.mode !== "browse")
                return
            if (contentHeight - contentY - height > height)
                return
            if (count === countAtLastFetch && !moving)
                return
            countAtLastFetch = count
            if (root.source.canFetchMore(root.source.index(-1, -1)))
                root.source.fetchMore(root.source.index(-1, -1))
        }
        onContentYChanged: loadMoreIfNearEnd()
        onContentHeightChanged: moreCheck.restart()
        Timer { id: moreCheck; interval: 50; onTriggered: view.loadMoreIfNearEnd() }
        Connections {
            target: root.source
            function onLoadingChanged() {
                if (!root.source.loading) {
                    moreCheck.restart()
                    if (puller.refreshing)
                        puller.refreshing = false
                }
            }
        }

        header: Column {
            width: view.width
            spacing: MTokens.space.l
            bottomPadding: view.count > 0 ? MTokens.space.s : 0
            Loader {
                width: parent.width
                active: root.lead !== null
                sourceComponent: root.lead
                visible: active
            }
            // Skeleton: a page never seen as this identity.
            Column {
                objectName: "shelfSkeleton"
                visible: root.showingSkeleton && !root.idle
                x: root.sideMargin
                width: parent.width - 2 * root.sideMargin
                spacing: MTokens.space.m
                Accessible.role: Accessible.StaticText
                Accessible.name: qsTr("Loading")
                Accessible.ignored: !visible
                Repeater {
                    model: 2
                    delegate: Column {
                        spacing: MTokens.space.m
                        width: parent.width
                        bottomPadding: MTokens.space.l
                        Skeleton { width: Math.min(220, parent.width * 0.6); height: MTokens.fontSize("title"); radius: MTokens.radius.xs }
                        Row {
                            spacing: MTokens.space.m
                            Repeater {
                                model: Math.max(2, Math.ceil(parent.parent.width / (MTokens.cardArtwork + MTokens.space.m)))
                                delegate: Column {
                                    spacing: MTokens.space.s
                                    Skeleton { width: MTokens.cardArtwork; height: MTokens.cardArtwork; radius: MTokens.radius.s }
                                    Skeleton { width: MTokens.cardArtwork * 0.8; height: MTokens.fontSize("body"); radius: MTokens.radius.xs }
                                }
                            }
                        }
                    }
                }
            }
            // A failed first load (7.14): the message and Try again.
            Column {
                objectName: "shelfError"
                visible: root.failed && !root.idle
                x: root.sideMargin
                width: parent.width - 2 * root.sideMargin
                spacing: MTokens.space.m
                topPadding: MTokens.space.xl
                Icon { anchors.horizontalCenter: parent.horizontalCenter; name: "offline"; size: 40; color: Theme.textSecondary }
                MText {
                    width: parent.width
                    role: "titleSmall"
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: qsTr("Couldn't load this page")
                    Accessible.role: Accessible.StaticText
                    Accessible.name: text + ". " + root.source.error
                    Accessible.ignored: false
                }
                MText {
                    width: parent.width
                    secondary: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: EngineBridge.online ? root.source.error : qsTr("You're offline. It will work again once you're back online.")
                }
                MButton {
                    objectName: "shelfRetry"
                    anchors.horizontalCenter: parent.horizontalCenter
                    variant: "tonal"
                    iconName: "repeat"
                    text: qsTr("Try again")
                    onClicked: root.source.reload()
                }
            }
        }

        delegate: MShelfRow {
            required property var model
            required property int index
            width: view.width
            shelf: ({ title: model.title, strapline: model.strapline, moreBrowseId: model.moreBrowseId,
                      moreBrowseParams: model.moreBrowseParams, cards: model.cards, tracks: model.tracks })
            mode: root.mode
            sideMargin: root.sideMargin
            sizeClass: root.sizeClass
            // A Home chip loads another page: the shelves it replaces dim until the new ones arrive.
            opacity: root.source.replacing ? 0.5 : 1
            Behavior on opacity { NumberAnimation { duration: Theme.motion.normal } }
            onOpenCard: card => root.openCard(card)
            onPlayTracks: (tracks, i) => root.playTracks(tracks, i, model.title)
            onMenu: (item, anchor) => root.menu(item, anchor)
            onMoreClicked: root.moreClicked(model.moreBrowseId, model.moreBrowseParams, model.title)
            onShowAllClicked: root.showAllClicked(model.title)
        }

        footer: Item {
            width: view.width
            height: root.source.loadingMore && view.count > 0 ? 72 : 0
            Skeleton { anchors.centerIn: parent; width: 200; height: 16; visible: parent.height > 0 }
        }

    }
}
