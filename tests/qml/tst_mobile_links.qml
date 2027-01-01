import QtQuick
import QtTest
import YtmDesktop

// Links and shared text from other apps (14.2.4, ADR-0320, ADR-0321): LinkInbox stands in for
// Android's intents here. Pages open at once; play, Jam and search only ever prefill a sheet,
// and nothing acts until the user taps (ADR-0076). A link that arrives before the shell exists
// (a cold start) waits in LinkInbox.
TestCase {
    id: tc
    name: "MobileLinks"
    width: 412
    height: 915
    visible: true
    when: windowShown

    Component {
        id: shellComp
        MShell {
            width: tc.width
            height: tc.height
            player: MDemoPlayer { queue: [{ title: "Paper Lanterns", artistsText: "Ivy Marlowe" }] }
        }
    }

    function initTestCase() {
        verify(ytmFixtures.install({}))
    }
    function cleanupTestCase() {
        ytmFixtures.clear()
        LinkInbox.reset()
    }
    function init() {
        LinkInbox.reset()
        AppSettings.setValue("ui.motion.enabled", false)
    }
    function cleanup() {
        MOverlays.closeAll()
        AppSettings.setValue("ui.motion.enabled", true)
    }
    function makeShell() {
        const shell = createTemporaryObject(shellComp, tc)
        verify(shell)
        tryVerify(() => shell.currentPage !== null)
        tryVerify(() => LinkInbox.isReady)
        return shell
    }
    function sheetSettled(sheet) {
        const panel = findChild(sheet, "sheetPanel")
        tryVerify(() => Math.abs(panel.y - sheet.restY) < 1)
        wait(50) // the buttons are laid out (with motion off nothing else waits a frame)
    }

    function test_coldStartLinkWaitsForTheShell() {
        LinkInbox.deliver("view", "unrecorded://browse/MPREb_4pL8gzRtw1p")
        compare(LinkInbox.pending, 1)
        compare(LinkInbox.delivered, 0)
        const shell = makeShell()
        compare(LinkInbox.pending, 0)
        tryCompare(shell.navigator.current, "page", "album")
        compare(shell.navigator.current.props.browseId, "MPREb_4pL8gzRtw1p")
        verify(!shell.confirmSheet.opened) // a page to look at needs no question
    }

    function test_jamLinkPrefillsAndNeverJoins() {
        const shell = makeShell()
        const before = Jam.connection
        LinkInbox.deliver("view", "unrecorded://jam/AbCdEfGhIjKlMnOpQrStUv")
        verify(shell.confirmSheet.opened)
        compare(shell.confirmSheet.title, "Join this Jam?")
        const body = findChild(shell.confirmSheet, "confirmBody")
        verify(body.text.indexOf("unrecorded://jam/AbCdEfGhIjKlMnOpQrStUv") >= 0)
        verify(body.text.indexOf("Join only if you know who shared it") >= 0)
        compare(body.textFormat, Text.PlainText)
        compare(findChild(shell.confirmSheet, "confirmAccept").text, "Join")
        wait(300)
        compare(Jam.connection, before) // nothing joined on its own
        sheetSettled(shell.confirmSheet)
        mouseClick(findChild(shell.confirmSheet, "confirmCancel"))
        verify(!shell.confirmSheet.opened)
        compare(Jam.connection, before)
    }

    function test_playLinkAsksFirst() {
        const shell = makeShell()
        const intake = findChild(shell, "linkIntake")
        LinkInbox.deliver("share", "Check out this song on YouTube Music: https://music.youtube.com/watch?v=dQw4w9WgXcQ&si=abc")
        verify(shell.confirmSheet.opened)
        compare(intake.lastRequest.kind, "play")
        compare(findChild(shell.confirmSheet, "confirmAccept").text, "Play")
        compare(shell.goBack(), "overlay") // Back closes it without playing
        verify(!shell.confirmSheet.opened)
    }

    function test_sharedTextOffersASearch() {
        const shell = makeShell()
        LinkInbox.deliver("share", "  daft punk\n around the world\u202E ")
        verify(shell.confirmSheet.opened)
        compare(shell.confirmSheet.title, "Search for this?")
        compare(findChild(shell.confirmSheet, "confirmBody").text, "\u201cdaft punk around the world\u201d")
        compare(shell.navigator.currentTab, 0) // nothing searched yet
        sheetSettled(shell.confirmSheet)
        mouseClick(findChild(shell.confirmSheet, "confirmAccept"))
        tryCompare(shell.navigator, "currentTab", 1)
        tryCompare(shell.navigator.current, "page", "search")
        compare(shell.navigator.current.props.query, "daft punk around the world")
    }

    function test_refusedLinkShowsASnackbarOnly() {
        const shell = makeShell()
        LinkInbox.deliver("view", "unrecorded://watch?v=dQw4w9WgXcQ\" --flag")
        verify(!shell.confirmSheet.opened)
        tryVerify(() => shell.snackbar.shown)
        compare(shell.snackbar.text, "Unrecorded can't open that link")
        compare(shell.navigator.current.page, "home")
    }
}
