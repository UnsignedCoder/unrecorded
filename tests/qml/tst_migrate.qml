import QtQuick
import QtTest
import YtmDesktop

// Migrate & sync (ADR-0191 to ADR-0195) without an engine: the page against a stand-in service
// in each state (nothing loaded, choosing, running, review, sync preview, sync running). Saves
// screenshots when YTM_SHOTS_DIR is set.
Item {
    id: stage
    width: 1100
    height: 1500
    // The window's own background, so screenshots look like the app.
    Rectangle { anchors.fill: parent; color: Theme.background }

TestCase {
    id: tc
    name: "Migrate"
    when: windowShown
    width: 1100
    height: 1500

    QtObject {
        id: fakeRouter
        property var current: ({ page: "migrate", props: {} })
        property string lastPage: ""
        function go(page, props) { lastPage = page }
    }

    // The same shape as the Migration singleton.
    QtObject {
        id: fake
        property var state: ({})
        property var reviewItems: []
        property var ytmPlaylists: [{ id: "PL1", title: "Road trip", count: 12 }]
        property string message: ""
        property string redirectUri: "http://127.0.0.1:43821/callback"
        property bool available: true
        property var calls: []
        signal reviewSearchResults(string key, var candidates)
        function record(name, args) { calls = calls.concat([{ name: name, args: args }]) }
        function isValidClientId(id) { return /^[0-9a-f]{32}$/.test(id) }
        function connectSpotify() { record("connectSpotify", []) }
        function copyRedirectUri() { record("copyRedirectUri", []) }
        function settingsUpdated() { record("settingsUpdated", []) }
        function cancelConnect() { record("cancelConnect", []) }
        function disconnectSpotify() { record("disconnectSpotify", []) }
        function openDeveloperDashboard() { record("openDeveloperDashboard", []); return true }
        function openExportPage() { record("openExportPage", []); return true }
        function loadFromSpotify() { record("loadFromSpotify", []) }
        function importExport(list) { record("importExport", [list]) }
        function startMigration(sel) { record("startMigration", [sel]) }
        function pause() { record("pause", []) }
        function resume() { record("resume", []) }
        function cancel() { record("cancel", []) }
        function clearJob() { record("clearJob", []) }
        function resolveReview(key, vid) { record("resolveReview", [key, vid]) }
        function searchForReview(key, q) { record("searchForReview", [key, q]) }
        function applyReview() { record("applyReview", []) }
        function previewSync(mode, pairs) { record("previewSync", [mode, pairs]) }
        function confirmSync() { record("confirmSync", []) }
        function discardSync() { record("discardSync", []) }
        function setSyncEnabled(b) { record("setSyncEnabled", [b]) }
        function setPollMinutes(m) { record("setPollMinutes", [m]) }
        function syncNow() { record("syncNow", []) }
        function previewSyncNow() { record("previewSyncNow", []) }
        function resolvePending(id, apply) { record("resolvePending", [id, apply]) }
        function undoLastSync(id) { record("undoLastSync", [id]) }
        function removePair(id) { record("removePair", [id]) }
        function last(name) {
            for (let i = calls.length - 1; i >= 0; --i)
                if (calls[i].name === name)
                    return calls[i]
            return null
        }
    }

    function baseState() {
        return {
            spotifyConnected: false, connecting: false, spotifyName: "",
            source: { origin: "none", liked: 0, albums: 0, artists: 0, skipped: 0, playlists: [] },
            loadingSource: false, sourceProgress: "", phase: "idle", paused: false, running: false,
            counts: { songs: 0, matched: 0, uncertain: 0, notFound: 0, skipped: 0, pending: 0, written: 0, toWrite: 0,
                      albumsDone: 0, albumsTotal: 0, artistsDone: 0, artistsTotal: 0, playlistsDone: 0, playlistsTotal: 0 },
            currentItem: "", lastError: "", syncEnabled: false, syncBusy: false, pollMinutes: 15, lastPoll: 0,
            pairs: [], setupPending: false, setupPairs: [], setupMode: "merge", accountMismatch: false
        }
    }
    function withSource(s) {
        s.spotifyConnected = true
        s.spotifyName = "Alex <b>Rivera</b>"
        s.source = { origin: "api", liked: 4812, albums: 63, artists: 41, skipped: 7, playlists: [
            { index: 0, name: "Road trip", tracks: 120, total: 120, readable: true, owned: true, spotifyId: "a00000000000000000000p" },
            { index: 1, name: "<img src=x> Late night", tracks: 48, total: 48, readable: true, owned: true, spotifyId: "b00000000000000000000p" },
            { index: 2, name: "Today's Top Hits", tracks: 0, total: 50, readable: false, owned: false, spotifyId: "c00000000000000000000p" }] }
        return s
    }

    Component { id: pageComponent; MigratePage { width: 1100; height: 1500; router: fakeRouter; service: fake } }

    function findByObjectName(item, name) {
        if (item.objectName === name)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByObjectName(item.children[i], name)
            if (found)
                return found
        }
        if (item.contentItem && item.contentItem !== item) {
            const found = findByObjectName(item.contentItem, name)
            if (found)
                return found
        }
        return null
    }
    function findByText(item, text) {
        if (item.text === text && item.visible)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByText(item.children[i], text)
            if (found)
                return found
        }
        return null
    }
    function findAllByObjectName(item, name, out) {
        if (item.objectName === name)
            out.push(item)
        for (let i = 0; i < item.children.length; ++i)
            findAllByObjectName(item.children[i], name, out)
        return out
    }
    function shot(name) {
        const dir = typeof ytmShotsDir !== "undefined" ? ytmShotsDir : ""
        if (dir === "")
            return
        const image = grabImage(stage.Window.contentItem)
        image.save(dir + "/" + name + ".png")
    }

    /** Scrolls the page so the item is on screen, then clicks it (an off-window click does nothing). */
    function tap(page, item) {
        verify(item, "item exists")
        verify(item.visible, "item is visible")
        const y = item.mapToItem(page.contentItem, 0, 0).y
        if (y - page.contentY < 0 || y - page.contentY + item.height > page.height)
            page.contentY = Math.max(0, Math.min(y - 200, page.contentHeight - page.height))
        waitForRendering(page)
        mouseClick(item)
    }

    function init() {
        compare(AppSettings.setValue("migration.spotify_client_id", ""), "")
        fake.calls = []
        fake.state = baseState()
        fake.reviewItems = []
        fake.message = ""
    }

    function test_guideWalksThroughCreatingASpotifyApp() {
        const page = createTemporaryObject(pageComponent, stage)
        verify(page)
        waitForRendering(page)
        verify(findByObjectName(page, "connectCard").visible)
        verify(findByObjectName(page, "exportCard").visible)
        verify(findByObjectName(page, "exportSteps").visible, "the no-developer-app path has its own steps")
        verify(!findByObjectName(page, "selectionCard").visible)
        verify(!findByObjectName(page, "progressCard").visible)
        const guide = findByObjectName(page, "clientIdGuide")
        verify(guide.visible, "no client id yet: the step-by-step guide shows")
        verify(!findByObjectName(page, "connectRow").visible)
        compare(findByObjectName(page, "redirectUriText").text, "http://127.0.0.1:43821/callback")
        verify(findByText(guide, qsTr("Tick \"Web API\", accept the terms, and click Save")) !== null)
        compare(fake.calls.length, 0, "nothing happens without a click")
        shot("migrate-1-guide")

        tap(page, findByObjectName(page, "openDashboardButton"))
        verify(fake.last("openDeveloperDashboard"))
        tap(page, findByObjectName(page, "copyRedirectButton"))
        verify(fake.last("copyRedirectUri"))
        compare(findByObjectName(page, "copyRedirectButton").text, qsTr("Copied"))

        const field = findByObjectName(page, "clientIdField")
        const save = findByObjectName(page, "saveClientIdButton")
        verify(!save.enabled)
        field.text = "not-a-client-id"
        verify(field.error)
        verify(!save.enabled)
        field.text = "0123456789abcdef0123456789abcdef"
        verify(!field.error)
        verify(save.enabled)
        tap(page, save)
        verify(fake.last("connectSpotify"), "saving tests the connection by signing in")
        compare(AppSettings.value("migration.spotify_client_id"), "0123456789abcdef0123456789abcdef")
        waitForRendering(page)
        verify(!guide.visible, "the guide folds away once a client id is saved")
        verify(findByObjectName(page, "connectRow").visible)
        tap(page, findByObjectName(page, "showStepsButton"))
        verify(guide.visible, "the steps can be opened again")
    }

    function test_openingTheExportPage() {
        const page = createTemporaryObject(pageComponent, stage)
        waitForRendering(page)
        tap(page, findByObjectName(page, "openExportPageButton"))
        verify(fake.last("openExportPage"))
    }

    function test_choosingWhatToMigrate() {
        fake.state = withSource(baseState())
        const page = createTemporaryObject(pageComponent, stage)
        waitForRendering(page)
        verify(findByObjectName(page, "selectionCard").visible)
        verify(findByText(page, "Connected as Alex <b>Rivera</b>") !== null, "names are plain text")
        verify(findByObjectName(page, "estimateLabel").text.indexOf("hours") > 0, "a 5,000-song library is hours, said up front")
        shot("migrate-2-choose")
        tap(page, findByObjectName(page, "startButton"))
        const call = fake.last("startMigration")
        verify(call)
        compare(call.args[0].liked, true)
        compare(call.args[0].playlistIndexes.length, 2, "the unreadable playlist isn't picked")
        compare(call.args[0].albums, false)
    }

    function test_progressPausesAndResumes() {
        const s = withSource(baseState())
        s.phase = "matching"
        s.running = true
        s.currentItem = "Bohemian Rhapsody - Queen"
        s.counts = { songs: 4980, matched: 1712, uncertain: 64, notFound: 21, skipped: 0, pending: 3183, written: 0, toWrite: 5148,
                     albumsDone: 0, albumsTotal: 63, artistsDone: 0, artistsTotal: 41, playlistsDone: 0, playlistsTotal: 2 }
        fake.state = s
        const page = createTemporaryObject(pageComponent, stage)
        waitForRendering(page)
        verify(findByObjectName(page, "progressCard").visible)
        verify(!findByObjectName(page, "selectionCard").visible)
        shot("migrate-3-progress")
        tap(page, findByObjectName(page, "pauseButton"))
        verify(fake.last("pause"))
        const p = Object.assign({}, s)
        p.paused = true
        p.running = false
        fake.state = p
        waitForRendering(page)
        verify(findByObjectName(page, "resumeButton").visible)
        tap(page, findByObjectName(page, "resumeButton"))
        verify(fake.last("resume"))
    }

    function test_reviewPicksSkipsAndApplies() {
        const s = withSource(baseState())
        s.phase = "review"
        s.counts = { songs: 4980, matched: 4895, uncertain: 64, notFound: 21, skipped: 0, pending: 0, written: 5010, toWrite: 5148,
                     albumsDone: 61, albumsTotal: 63, artistsDone: 41, artistsTotal: 41, playlistsDone: 2, playlistsTotal: 2 }
        fake.state = s
        fake.reviewItems = [
            { key: "sp:x1", title: "Intro", artists: "The xx", album: "xx", duration: 127, confidence: "uncertain", candidates: [
                { videoId: "aaaaaaaaaaa", title: "Intro", artists: "The xx", album: "xx", duration: 128, explicit: false, score: 0.78 },
                { videoId: "bbbbbbbbbbb", title: "Intro (Live)", artists: "The xx", album: "", duration: 200, explicit: false, score: 0.55 }] },
            { key: "sp:x2", title: "<script>alert(1)</script>", artists: "Unknown", album: "", duration: 0, confidence: "not_found", candidates: [] }]
        const page = createTemporaryObject(pageComponent, stage)
        waitForRendering(page)
        const items = findAllByObjectName(page, "reviewItem", [])
        compare(items.length, 2)
        verify(findByText(page, "<script>alert(1)</script> · Unknown") !== null, "a hostile title shows as text")
        page.contentY = Math.max(0, items[0].mapToItem(page.contentItem, 0, 0).y - 40)
        waitForRendering(page)
        shot("migrate-4-review")
        tap(page, findByText(items[0], qsTr("Use this")))
        compare(fake.last("resolveReview").args[0], "sp:x1")
        compare(fake.last("resolveReview").args[1], "aaaaaaaaaaa")
        tap(page, findByText(items[1], qsTr("Skip this song")))
        compare(fake.last("resolveReview").args[1], "", "skip")
        tap(page, findByObjectName(page, "applyReviewButton"))
        verify(fake.last("applyReview"))
    }

    function test_syncPreviewNeedsConfirmationForRemovals() {
        const s = withSource(baseState())
        fake.state = s
        const page = createTemporaryObject(pageComponent, stage)
        waitForRendering(page)
        // Set up: Spotify is the source of truth by default; preview sends exactly that.
        tap(page, findByObjectName(page, "previewSyncButton"))
        const call = fake.last("previewSync")
        compare(call.args[0], "spotify")
        compare(call.args[1].length, 1)
        compare(call.args[1][0].liked, true)
        verify(!fake.last("confirmSync"), "a preview is not a confirmation")

        const p = Object.assign({}, s)
        p.setupPending = true
        p.setupMode = "spotify"
        p.setupPairs = [{ id: "liked", name: "Liked Songs", liked: true, status: "preview", statusText: "", lastSync: 0, linked: 0,
                          pendingAdds: 312, pendingRemoves: 27, unmatched: 9, canUndo: false, pending: [
                              { op: "add_ytm", title: "Midnight City", artists: "M83" }, { op: "add_ytm", title: "Teardrop", artists: "Massive Attack" },
                              { op: "remove_ytm", title: "Old Song", artists: "Someone" }] }]
        fake.state = p
        waitForRendering(page)
        const preview = findByObjectName(page, "syncPreview")
        verify(preview.visible)
        page.contentY = Math.max(0, preview.mapToItem(page.contentItem, 0, 0).y - 300)
        waitForRendering(page)
        shot("migrate-5-sync-preview")
        const confirm = findByObjectName(page, "confirmSyncButton")
        verify(!confirm.enabled, "removals need the explicit acknowledgement")
        tap(page, findByObjectName(page, "understoodToggle"))
        verify(confirm.enabled)
        tap(page, confirm)
        verify(fake.last("confirmSync"))
    }

    function test_syncRunningShowsTheGuardAndOffSwitch() {
        const s = withSource(baseState())
        s.syncEnabled = true
        s.pairs = [{ id: "liked", name: "Liked Songs", liked: true, status: "needs_confirmation",
                     statusText: "This sync would remove 140 of 4,900 songs (more than 25).", lastSync: 0, linked: 4900,
                     pendingAdds: 0, pendingRemoves: 140, unmatched: 0, canUndo: true, pending: [] }]
        fake.state = s
        const page = createTemporaryObject(pageComponent, stage)
        waitForRendering(page)
        const toggle = findByObjectName(page, "syncEnabledToggle")
        verify(toggle.visible)
        verify(toggle.checked)
        page.contentY = Math.max(0, toggle.mapToItem(page.contentItem, 0, 0).y - 300)
        waitForRendering(page)
        shot("migrate-6-sync-running")
        tap(page, findByText(page, qsTr("Don't, pause this pair")))
        compare(fake.last("resolvePending").args[1], false)
        tap(page, toggle)
        compare(fake.last("setSyncEnabled").args[0], false)
    }
}
}
