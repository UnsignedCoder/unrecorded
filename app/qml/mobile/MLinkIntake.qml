import QtQuick
import YtmDesktop

// Links and shared text from other apps (14.2.4, ADR-0320, ADR-0321). Android's MainActivity
// hands every VIEW (`unrecorded://…`) and SEND (text/plain) intent to LinkInbox, which parses it
// with the desktop's LinkRouter and waits until this object says the shell is ready. Then:
//   - route (a playlist, album, artist or browse page): opened at once; it only shows something
//   - play: "Play this song?" sheet; nothing plays until the user taps Play
//   - jam: "Join this Jam?" sheet with the link filled in; joining is the user's tap (ADR-0076)
//   - search (shared text with no link of ours): "Search for …?"; nothing is sent until the tap
//   - refused: a snackbar; the link itself is never shown or logged
// Every sheet is the shell's confirm sheet: Back, the scrim or Cancel close it without acting.
Item {
    id: intake
    /** The MShell this belongs to (navigator, confirm sheet, snackbar). */
    property var shell: null
    /** The last sheet request made from a link (tests read it). */
    property var lastRequest: null
    visible: false

    /** Acts on one LinkInbox action. */
    function handle(action) {
        if (!shell || !action)
            return
        switch (action.kind) {
        case "route":
            shell.navigator.go(action.page, action.props || {})
            return
        case "play": {
            const videoId = String(action.videoId || "")
            ask({ title: qsTr("Play this song?"),
                  body: qsTr("A link from another app wants to play something. It starts only when you tap Play."),
                  acceptText: qsTr("Play"),
                  kind: "play",
                  onAccepted: () => EngineBridge.playRadio(videoId) })
            return
        }
        case "jam": {
            const link = "unrecorded://jam/" + String(action.joinToken || "")
            ask({ title: qsTr("Join this Jam?"),
                  body: qsTr("Join only if you know who shared it. Everyone in the Jam sees your name and what you add.") + "\n\n" + link,
                  acceptText: qsTr("Join"),
                  kind: "jam",
                  onAccepted: () => Jam.join(link) })
            return
        }
        case "search": {
            const text = String(action.text || "")
            ask({ title: qsTr("Search for this?"),
                  body: "\u201c" + text + "\u201d",
                  acceptText: qsTr("Search"),
                  kind: "search",
                  onAccepted: () => intake.search(text) })
            return
        }
        default:
            shell.showToast(qsTr("Unrecorded can't open that link"), "", null)
        }
    }
    function ask(request) {
        lastRequest = request
        shell.confirmSheet.ask(request, null)
    }
    /** Opens Search with the text (the Search page runs it once it's open). */
    function search(text) {
        const nav = shell.navigator
        nav.currentTab = nav.tabIndex("search")
        nav.go("search", { query: text })
    }

    Connections {
        target: LinkInbox
        function onLinkAction(action) { intake.handle(action) }
    }
    // Links that arrived while the app was starting wait in LinkInbox until now.
    Component.onCompleted: Qt.callLater(() => LinkInbox.ready())
}
