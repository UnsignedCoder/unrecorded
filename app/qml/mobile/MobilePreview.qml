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
    MDemoListening { id: demoListening }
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

    /** The first item called `name` under `root` (breadth-first), or null. */
    function findChild(root, name) {
        const queue = [root]
        while (queue.length > 0) {
            const item = queue.shift()
            if (!item)
                continue
            if (item.objectName === name)
                return item
            const kids = item.children || []
            for (let i = 0; i < kids.length; ++i)
                queue.push(kids[i])
            if (item.contentItem && item.contentItem !== item && kids.indexOf(item.contentItem) < 0)
                queue.push(item.contentItem)
        }
        return null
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
        case "detail":
        case "album": return [() => nav.go("album", { browseId: "MPREb_fxHarbourLights", title: "Harbour Lights", subtitle: "Ivy Marlowe", tint: "#b0485a" })]
        case "playlist": return [() => nav.selectTab(2, true), () => nav.go("playlist", { playlistId: "PLfxRoadTrip2026", title: "Road trip 2026", tint: "#9a5a2f" })]
        // 14.6.3 / 14.6.4 (the pages' fixtures: MLibraryFixtures).
        case "playlistedit": return [() => nav.selectTab(2, true), () => nav.go("playlist", { playlistId: "PLfxRoadTrip2026", title: "Road trip 2026", tint: "#9a5a2f" }),
                                     () => findChild(shell.currentPage, "collectionEdit").clicked()]
        case "playlistscrolled": return [() => nav.selectTab(2, true), () => nav.go("playlist", { playlistId: "PLfxRoadTrip2026", title: "Road trip 2026", tint: "#9a5a2f" }),
                                         () => { const p = shell.currentPage; p.flickable.contentY = p.flickable.originY + 520 }]
        case "librarygrid": return [() => nav.selectTab(2, true), () => shell.currentPage.layout = "grid"]
        case "librarysongs": return [() => nav.selectTab(2, true), () => shell.currentPage.section = "songs"]
        case "downloads": return [() => nav.selectTab(2, true), () => shell.currentPage.section = "downloads"]
        case "librarysort": return [() => nav.selectTab(2, true), () => findChild(shell.currentPage, "librarySort").clicked()]
        case "artist": return [() => nav.go("artist", { channelId: demoContent.library.channelOf("Ivy Marlowe"), title: "Ivy Marlowe", tint: "#8a3f6a" })]
        case "artistscrolled": return [() => nav.go("artist", { channelId: demoContent.library.channelOf("Ivy Marlowe"), title: "Ivy Marlowe", tint: "#8a3f6a" }),
                                       () => { const p = shell.currentPage; p.flickable.contentY = p.flickable.originY + p.heroHeight }]
        case "seeall": return [() => nav.go("seeall", { browseId: demoContent.library.channelOf("Ivy Marlowe"), browseParams: "fxAlbums", title: "Albums" })]
        case "addtoplaylist": return [() => shell.menuHost.openPlaylistPicker(["fxPaper0001"], "Paper Lanterns")]
        case "newplaylist": return [() => nav.selectTab(2, true), () => findChild(shell.currentPage, "libraryNewPlaylist").clicked()]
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
        // 14.6.6 settings pages and 14.6.8 error UX.
        case "settings-data": return [() => nav.go("settings", { title: qsTr("Settings") }), () => nav.go("settingsSection", { section: "data", title: qsTr("Data and downloads") })]
        case "settings-appearance": return [() => nav.go("settings", { title: qsTr("Settings") }), () => nav.go("settingsSection", { section: "appearance", title: qsTr("Appearance") })]
        case "settings-account": return [() => nav.go("settingsSection", { section: "account", title: qsTr("Account") })]
        case "settings-playback": return [() => nav.go("settingsSection", { section: "playback", title: qsTr("Playback") })]
        case "choice": return [() => nav.go("settingsSection", { section: "data", title: qsTr("Data and downloads") }),
                               () => findByName(shell.currentPage, "set_mobileQuality").clicked()]
        case "confirm": return [() => nav.go("settingsSection", { section: "data", title: qsTr("Data and downloads") }),
                                () => shell.confirmSheet.ask({ title: qsTr("Clear the audio cache?"), body: qsTr("Songs you played are deleted from this phone. Your downloads are kept."), acceptText: qsTr("Clear"), destructive: true, onAccepted: () => {} })]
        case "themes-page": return [() => nav.go("themes", { title: qsTr("Themes") })]
        case "history": return [() => nav.go("history", { title: qsTr("History"), fixture: demoListening.history, stats: demoListening.stats })]
        case "liner": return [() => nav.go("liner", { title: qsTr("Liner Notes"), fixture: demoListening.liner })]
        case "about": return [() => nav.go("about", { title: qsTr("About") })]
        case "offline": return [() => { MOffline.active = true }, () => nav.go("history", { title: qsTr("History"), fixture: demoListening.history, stats: demoListening.stats }),
                                () => { demoListening.history.error = qsTr("The listening history couldn't be read."); demoListening.history.clear() }]
        default: return []
        }
    }
    function findByName(item, name) {
        if (!item)
            return null
        if (item.objectName === name)
            return item
        const kids = item.children || []
        for (let i = 0; i < kids.length; ++i) {
            const hit = findByName(kids[i], name)
            if (hit)
                return hit
        }
        if (item.contentItem && kids.indexOf(item.contentItem) < 0)
            return findByName(item.contentItem, name)
        return null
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
