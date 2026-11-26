import QtQuick
import QtQuick.Window
import YtmDesktop

// Phase 6.4 design-system gallery: every component on real data (Explore + Home), themed.
// Replaced by the real shell in 6.5 (docs/ui/QT_UI.md).
Window {
    id: root
    width: 1280
    height: 820
    visible: true
    color: Theme.background
    title: qsTr("YTM Desktop: design system")

    ShelfPageModel { id: explore; browseId: "FEmusic_explore" }
    ShelfPageModel { id: home; browseId: "FEmusic_home" }

    Flickable {
        anchors.fill: parent
        contentHeight: page.implicitHeight + 48
        clip: true

        Column {
            id: page
            x: 32
            y: 24
            width: root.width - 64
            spacing: Theme.spacing.xl

            Label { role: "display"; text: qsTr("Design system") }
            Label { secondary: true; text: qsTr("Theme: %1 · backend: %2").arg(Theme.name).arg(EngineBridge.backend) }

            Row {
                spacing: Theme.spacing.m
                Button { text: qsTr("Play"); iconName: "play" }
                Button { text: qsTr("Shuffle"); iconName: "shuffle"; variant: "tonal" }
                Button { text: qsTr("Show all"); variant: "text" }
                Button { text: qsTr("Disabled"); enabled: false }
                Item { width: 16; height: 1 }
                IconButton { iconName: "skip-previous"; toolTip: qsTr("Previous") }
                IconButton { iconName: "play"; variant: "filled"; toolTip: qsTr("Play") }
                IconButton { iconName: "skip-next"; toolTip: qsTr("Next") }
                IconButton { iconName: "shuffle"; active: true; toolTip: qsTr("Shuffle on") }
                IconButton { iconName: "repeat-one"; toolTip: qsTr("Repeat one") }
                IconButton { iconName: "thumb-up"; toolTip: qsTr("Like") }
                IconButton { iconName: "more"; toolTip: qsTr("More"); onClicked: menu.popup() }
                ContextMenu {
                    id: menu
                    MenuItem { text: qsTr("Play next"); iconName: "queue" }
                    MenuItem { text: qsTr("Add to queue"); iconName: "add" }
                    MenuSeparator {}
                    MenuItem { text: qsTr("Start radio"); iconName: "radio" }
                    MenuItem { text: qsTr("Download"); iconName: "download"; enabled: false }
                }
            }

            Row {
                spacing: Theme.spacing.s
                Repeater {
                    model: explore.chips.length > 0 ? explore.chips : [{ label: qsTr("Relax") }, { label: qsTr("Workout") }, { label: qsTr("Focus") }]
                    delegate: Chip { required property var modelData; required property int index; text: modelData.label; checked: index === 0 }
                }
            }

            Column {
                spacing: Theme.spacing.s
                width: 520
                Label { role: "caption"; secondary: true; text: qsTr("Seek bar with buffered ranges (hover for time)") }
                Slider {
                    width: 520
                    from: 0; to: 213
                    value: 64
                    bufferedRanges: [[0, 120], [150, 180]]
                    hoverText: (v) => Math.floor(v / 60) + ":" + String(Math.floor(v % 60)).padStart(2, "0")
                }
            }

            TabBar { width: 520; model: [qsTr("Up next"), qsTr("Lyrics"), qsTr("Related")] }

            Row {
                spacing: Theme.spacing.m
                Skeleton { width: 160; height: 160; radius: Theme.radius.m }
                Column {
                    spacing: Theme.spacing.s
                    Skeleton { width: 220; height: 16 }
                    Skeleton { width: 160; height: 12 }
                    Button { text: qsTr("Show a toast"); variant: "tonal"; onClicked: toasts.show(qsTr("Added to queue"), qsTr("Undo"), () => {}) }
                    Button { text: qsTr("Open a dialog"); variant: "tonal"; onClicked: dialog.open() }
                }
            }

            Repeater {
                model: explore
                delegate: ShelfCarousel {
                    required property var model
                    width: page.width
                    visible: (model.cards || []).length > 0
                    shelf: ({ title: model.title, strapline: model.strapline, moreBrowseId: model.moreBrowseId, cards: model.cards })
                }
            }

            Label { role: "headline"; text: qsTr("Tracks") }
            Column {
                width: page.width
                Repeater {
                    model: home.count > 0 ? home.get(0).tracks.slice(0, 5) : []
                    delegate: TrackRow {
                        required property var modelData
                        required property int index
                        width: page.width
                        track: modelData
                        current: index === 1
                        onPlay: EngineBridge.playTracks(home.get(0).tracks, index, "Home")
                    }
                }
            }
        }
    }

    Dialog {
        id: dialog
        title: qsTr("Delete playlist?")
        destructive: true
        acceptText: qsTr("Delete")
        Label { width: 400; wrapMode: Text.Wrap; text: qsTr("“Road trip” will be removed from your library. This can't be undone.") }
    }

    ToastHost {
        id: toasts
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 24
    }
}
