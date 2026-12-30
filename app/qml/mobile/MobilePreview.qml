import QtQuick
import YtmDesktop

// The desktop window of ytm-mobile-preview (ADR-0285): the phone shell at a phone's size on
// made-up content. `scenario` puts it in a known state for screenshots (the preview's --shot);
// scenarioSettled() fires once that state has finished animating.
Window {
    id: win
    property string scenario: "home"
    signal scenarioSettled()

    width: 412
    height: 915
    visible: true
    color: Theme.background
    title: qsTr("Unrecorded: phone preview (%1 × %2 dp, %3)").arg(width).arg(height).arg(shell.sizeClass)

    MDemoContent { id: demoContent }
    MDemoPlayer {
        id: demoPlayer
        queue: demoContent.quickPicks
    }
    MShell {
        id: shell
        anchors.fill: parent
        demo: demoContent
        player: demoPlayer
        accountName: "Alex"
    }

    // The scenario's steps run one per tick, each after the previous one's animations.
    property int stepIndex: 0
    property int extraTicks: 0
    /** Search with the same recent searches every time (the preview profile outlives a run). */
    function openSearch() {
        shell.navigator.selectTab(1, true)
        const p = shell.currentPage
        p.suggestions.clearRecent()
        for (const q of ["lantern season", "the lowlights", "night bus home", "ivy marlowe"])
            p.suggestions.addRecent(q)
    }
    function plan(name) {
        const nav = shell.navigator
        const wait = () => {}
        switch (name) {
        case "scrolled": return [() => { const p = shell.currentPage; p.flickable.contentY = 420 }]
        case "home-chip": return [() => { const p = shell.currentPage; p.selectChip(p.source.chips[0]) }, wait]
        case "search": return [() => win.openSearch()]
        case "search-typing": return [() => win.openSearch(), () => { const p = shell.currentPage; p.field.edit(); p.field.text = "ivy" }, wait]
        case "search-results": return [() => win.openSearch(), () => shell.currentPage.submit("ivy marlowe"), wait]
        case "search-filtered": return [() => win.openSearch(), () => shell.currentPage.submit("ivy marlowe"), () => shell.currentPage.filterBy("Songs", "pvsearch-songs"), wait]
        case "search-none": return [() => win.openSearch(), () => shell.currentPage.submit("qwxz"), wait]
        case "charts": return [() => win.openSearch(), () => nav.go("charts", {}), wait]
        case "moods": return [() => win.openSearch(), () => nav.go("browse", { browseId: "FEmusic_moods_and_genres", title: qsTr("Moods & genres") }), wait]
        case "library": return [() => nav.selectTab(2, true)]
        case "detail": return [() => nav.go("album", { title: "Harbour Lights", subtitle: "Album · Ivy Marlowe · 2026", tint: "#b0485a" })]
        case "playlist": return [() => nav.selectTab(2, true), () => nav.go("playlist", { title: "Road trip 2026", subtitle: "Playlist · You · 52 songs", tint: "#9a5a2f", yours: true })]
        case "settings": return [() => nav.go("settings", { title: qsTr("Settings") })]
        case "account": return [() => shell.accountSheet.open(null)]
        case "themes": return [() => shell.themeSheet.open(null)]
        case "context": return [() => shell.openMenuFor({ videoId: "dQw4w9WgXcQ", title: "Paper Lanterns", artistsText: "Ivy Marlowe", artists: [{ id: "UCabcdefghijklmnopqrstuv", name: "Ivy Marlowe" }], albumId: "MPREb_abc", albumName: "Harbour Lights" }, null)]
        case "nowplaying": return [() => shell.nowPlaying.open(null)]
        case "nowplaying-plain": return [() => { demoPlayer.index = 2; demoPlayer.like = "like"; demoPlayer.repeat = "one" }, () => shell.nowPlaying.open(null)]
        case "queue": return [() => shell.nowPlaying.open(null), () => shell.queueSheet.openAt(null)]
        case "queue-undo": return [() => shell.nowPlaying.open(null), () => shell.queueSheet.openAt(null), () => shell.queueSheet.removeAt(2)]
        case "lyrics": return [() => shell.nowPlaying.open(null), () => shell.nowPlaying.openLyrics()]
        case "lyrics-plain": return [() => { demoPlayer.index = 2 }, () => shell.nowPlaying.open(null), () => shell.nowPlaying.openLyrics()]
        case "snackbar": return [() => shell.showToast(qsTr("Removed Paper Lanterns"), qsTr("Undo"), () => {})]
        default: return []
        }
    }
    Timer {
        id: tick
        interval: 900
        repeat: true // (restart() inside onTriggered would be undone as the one-shot ends)
        onTriggered: {
            const steps = win.plan(win.scenario)
            if (win.stepIndex >= steps.length) {
                // A slow first frame (debug build) can leave a page transition running: wait it out.
                if (shell.currentStack.animating && win.extraTicks++ < 10)
                    return
                tick.stop()
                win.scenarioSettled()
                return
            }
            try {
                steps[win.stepIndex++]()
            } catch (e) {
                console.warn("preview step failed:", e)
            }
        }
    }
    Component.onCompleted: {
        tick.start()
    }
}
