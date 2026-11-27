import QtQuick
import YtmDesktop

// What a page looks like in the frames before it exists (ADR-0039): pages are created
// asynchronously, so a click answers at once with the header we already know (the clicked
// card's art, title and subtitle, carried in the route's props) plus skeleton rows. The real
// page replaces it when ready and fills in from the network.
Item {
    id: root
    /** The route being opened: {page, props}. */
    property var route: ({ page: "home", props: {} })
    readonly property var seed: route && route.props ? route.props : ({})
    readonly property bool hasHeader: (seed.title || "") !== "" || (seed.thumbnail || "") !== ""
    readonly property bool round: route && route.page === "artist"
    /**
     * The page opens from a cache (ADR-0182): no skeletons in the frames before it exists, since
     * nothing will load visibly. A page never seen as this identity keeps them.
     */
    readonly property bool cached: route ? PageCacheInfo.isCached(route.page || "", route.props || ({})) : false
    clip: true
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Loading")

    Column {
        objectName: "placeholderSkeleton"
        visible: !root.cached
        x: Theme.spacing.xl
        width: parent.width - 2 * Theme.spacing.xl
        topPadding: Theme.spacing.xl
        spacing: Theme.spacing.l

        Row {
            visible: root.hasHeader
            width: parent.width
            spacing: Theme.spacing.xl
            Item {
                width: 224
                height: 224
                Artwork {
                    anchors.fill: parent
                    visible: (root.seed.thumbnail || "") !== ""
                    url: root.seed.thumbnail || ""
                    sizePx: 226 // the card's size: already decoded and cached, so it shows in the first frame
                    radius: root.round ? width / 2 : Theme.radius.l
                }
                Skeleton {
                    anchors.fill: parent
                    visible: (root.seed.thumbnail || "") === ""
                    radius: root.round ? width / 2 : Theme.radius.l
                }
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 224 - Theme.spacing.xl
                spacing: Theme.spacing.s
                Label {
                    width: parent.width
                    role: "display"
                    text: root.seed.title || ""
                }
                Label {
                    width: parent.width
                    visible: text !== ""
                    secondary: true
                    text: root.seed.subtitle || ""
                }
                Skeleton { width: 240; height: 16 }
            }
        }
        Skeleton { visible: !root.hasHeader; width: 320; height: 32 }
        Repeater {
            model: 8
            Skeleton { width: parent.width; height: 44 }
        }
    }
}
