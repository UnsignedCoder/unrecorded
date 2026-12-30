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

    // The scenario's steps run one per tick, each after the previous one's animations.
    property int stepIndex: 0
    property int extraTicks: 0
    function plan(name) {
        const nav = shell.navigator
        switch (name) {
        case "scrolled": return [() => { const p = shell.currentPage; p.flickable.contentY = 420 }]
        case "search": return [() => nav.selectTab(1, true)]
        case "library": return [() => nav.selectTab(2, true)]
        case "detail": return [() => nav.go("album", { title: "Harbour Lights", subtitle: "Album · Ivy Marlowe · 2026", tint: "#b0485a" })]
        case "playlist": return [() => nav.selectTab(2, true), () => nav.go("playlist", { title: "Road trip 2026", subtitle: "Playlist · You · 52 songs", tint: "#9a5a2f", yours: true })]
        case "settings": return [() => nav.go("settings", { title: qsTr("Settings") })]
        case "account": return [() => shell.accountSheet.open(null)]
        case "themes": return [() => shell.themeSheet.open(null)]
        case "context": return [() => shell.openMenuFor({ videoId: "dQw4w9WgXcQ", title: "Paper Lanterns", artistsText: "Ivy Marlowe", artists: [{ id: "UCabcdefghijklmnopqrstuv", name: "Ivy Marlowe" }], albumId: "MPREb_abc", albumName: "Harbour Lights" }, null)]
        case "nowplaying": return [() => shell.nowPlaying.open(null)]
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
        case "offline": return [() => { shell.offline = true }, () => nav.go("history", { title: qsTr("History"), fixture: demoListening.history, stats: demoListening.stats }),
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
