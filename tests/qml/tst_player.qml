import QtQuick
import QtTest
import YtmDesktop

// Player surfaces (7.1, 7.2, 7.3, 7.13) in no-engine mode: view state, time formatting,
// router links, and that every surface builds with the bridges idle.
TestCase {
    id: tc
    name: "Player"
    width: 1200
    height: 800
    visible: true
    when: windowShown

    Router { id: router }
    Component { id: barComp; PlayerBar { width: 1200 } }
    Component { id: nowPlayingComp; NowPlaying { width: 1200; height: 700 } }
    Component { id: queueComp; QueuePanel { width: 380; height: 700 } }
    Component { id: transportComp; TransportControls {} }
    Component { id: linksComp; ArtistLinks { track: ({ artists: [{ id: "UC1", name: "Ann" }, { id: "", name: "Bo" }], albumId: "MPREb_1", albumName: "Album" }) } }

    function init() {
        PlayerUi.router = router
        PlayerUi.nowPlayingOpen = false
        PlayerUi.queueOpen = false
    }

    function test_formatTime() {
        compare(PlayerUi.formatTime(0), "0:00")
        compare(PlayerUi.formatTime(65000), "1:05")
        compare(PlayerUi.formatTime(3723000), "1:02:03")
        compare(PlayerUi.formatTime(-5), "0:00")
    }

    function test_contextLabel() {
        compare(PlayerUi.contextLabel({ kind: "playlist", id: "PLx", title: "Mix" }), "Playing from Mix")
        compare(PlayerUi.contextLabel({ kind: "radio", id: "", title: "" }), "Playing from radio")
        compare(PlayerUi.contextLabel({ kind: "none", id: "", title: "" }), "")
    }

    function test_linksNavigateAndCloseNowPlaying() {
        PlayerUi.nowPlayingOpen = true
        PlayerUi.openArtist("UC1", "Ann")
        verify(!PlayerUi.nowPlayingOpen)
        compare(router.current.page, "artist")
        compare(router.current.props.channelId, "UC1")
        PlayerUi.openAlbum("MPREb_1", "Album")
        compare(router.current.page, "album")
        PlayerUi.openContext({ kind: "playlist", id: "VLPLx", title: "Mix" })
        compare(router.current.page, "playlist")
        compare(router.current.props.playlistId, "PLx")
        PlayerUi.openArtist("", "nobody") // no id: no navigation
        compare(router.current.page, "playlist")
    }

    function test_artistLinksClickThrough() {
        const l = createTemporaryObject(linksComp, tc)
        verify(l.implicitWidth > 0)
        mouseClick(l, 5, l.height / 2) // "Ann, "
        compare(router.current.page, "artist")
        compare(router.current.props.channelId, "UC1")
    }

    function test_toggles() {
        PlayerUi.toggleQueue()
        verify(PlayerUi.queueOpen)
        PlayerUi.toggleNowPlaying() // Now Playing replaces the drawer
        verify(PlayerUi.nowPlayingOpen)
        verify(!PlayerUi.queueOpen)
        PlayerUi.toggleNowPlaying()
        verify(!PlayerUi.nowPlayingOpen)
    }

    Component { id: saveComp; SaveQueueDialog {} }
    function test_saveDialogSignedOutExplainsAndIsLaidOut() {
        const d = createTemporaryObject(saveComp, tc)
        d.open()
        tryCompare(d, "opened", true)
        compare(d.title, "Sign in to save playlists")
        verify(d.height > 120)
        verify(d.footer.y > d.contentItem.y) // actions under the text, inside the dialog
        verify(d.footer.y + d.footer.height <= d.height + 1)
        d.close()
    }

    function test_surfacesBuildIdle() {
        const bar = createTemporaryObject(barComp, tc)
        verify(bar)
        verify(!bar.visible) // nothing playing: the bar hides itself
        const np = createTemporaryObject(nowPlayingComp, tc)
        verify(np)
        const q = createTemporaryObject(queueComp, tc)
        verify(q)
        const t = createTemporaryObject(transportComp, tc)
        compare(t.children.length, 5) // shuffle, previous, play, next, repeat
        verify(t.implicitWidth > 0)
    }
}
