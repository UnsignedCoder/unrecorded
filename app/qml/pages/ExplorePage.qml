import QtQuick
import YtmDesktop

// Explore (7.5): YTM's own entry buttons (New releases, Charts, Moods & genres) render as
// mood tiles, followed by new albums & singles, the mood/genre grid, trending and videos,
// with continuations on scroll. Charts opens the charts page with its country picker
// (Router.openCard maps FEmusic_charts to it).
ShelfPage {
    browseId: "FEmusic_explore"
    heading: qsTr("Explore")
}
