import QtQuick
import QtTest
import YtmDesktop

// Context menus (7.11), settings controls (7.12) and error states (7.14): no engine, no network.
TestCase {
    id: tc
    name: "MenusSettingsErrors"
    width: 900
    height: 700
    visible: true
    when: windowShown

    // Stand-in for Router: records navigation.
    QtObject {
        id: fakeRouter
        property var last: null
        function go(page, props) { last = { page: page, props: props } }
        function openCard(card) { last = { page: "open", props: card }; return true }
    }

    readonly property var song: ({ videoId: "dQw4w9WgXcQ", title: "Song", artists: [{ id: "UCabcdefghijklmnopqrstuv", name: "Ann" }],
                                   artistsText: "Ann", albumId: "MPREb_abc", albumName: "Album", like: "none" })

    Component { id: trackMenuComp; TrackMenu { router: fakeRouter } }
    Component { id: cardMenuComp; CardMenu { router: fakeRouter } }
    Component { id: hostComp; MenuHost { anchors.fill: parent; router: fakeRouter } }
    Component { id: rowComp; TrackRow { width: 600; track: tc.song } }
    Component { id: cardComp; Card { card: ({ kind: "album", title: "Album", browseId: "MPREb_abc" }) } }
    Component { id: errorComp; ErrorState { detail: "HTTP 500" } }
    Component { id: selectComp; Select { model: [{ value: "a", label: "A" }, { value: "b", label: "B" }]; selectedValue: "b" } }
    Component { id: settingsComp; SettingsPage { width: 900; height: 700; router: fakeRouter } }
    Component { id: spyComp; SignalSpy {} }
    function spyOn(target, signalName) { return createTemporaryObject(spyComp, tc, { target: target, signalName: signalName }) }

    // Menu entries are only effectively visible while the menu is open.
    function shown(comp, props) {
        const m = createTemporaryObject(comp, tc, props)
        m.popup(10, 10)
        tryVerify(() => m.opened)
        return m
    }

    function entry(menu, text) {
        for (let i = 0; i < menu.count; ++i) {
            const item = menu.itemAt(i)
            if (item && item.text === text)
                return item
        }
        return null
    }

    function test_trackMenuShowsEveryActionForAFullTrack() {
        const m = shown(trackMenuComp, { track: tc.song })
        for (const t of ["Play next", "Add to queue", "Start radio", "Go to album", "Go to artist", "Copy link", "Download", "Like"])
            verify(entry(m, t) !== null, t)
        verify(entry(m, "Go to album").visible)
        verify(entry(m, "Copy link").enabled)
        // No picker attached: the playlist entry is hidden (and collapses).
        verify(!entry(m, "Add to playlist…").visible)
        compare(entry(m, "Add to playlist…").height, 0)
        // Signed out (no engine): like and download need an account.
        verify(!entry(m, "Like").enabled)
        verify(!entry(m, "Download").enabled)
    }

    function test_trackMenuNavigatesWithTheRouter() {
        const m = shown(trackMenuComp, { track: tc.song })
        entry(m, "Go to album").triggered()
        compare(fakeRouter.last.page, "album")
        compare(fakeRouter.last.props.browseId, "MPREb_abc")
        entry(m, "Go to artist").triggered()
        compare(fakeRouter.last.page, "artist")
        compare(fakeRouter.last.props.channelId, "UCabcdefghijklmnopqrstuv")
    }

    function test_trackMenuHidesWhatTheTrackLacks() {
        const m = shown(trackMenuComp, { track: { videoId: "not valid!", title: "X" } })
        verify(!entry(m, "Go to album").visible)
        verify(!entry(m, "Go to artist").visible)
        verify(!entry(m, "Copy link").enabled) // malformed id: no link
    }

    function test_trackMenuFollowsTheDownload_data() {
        return [
            { tag: "none", state: "", text: "Download", enabled: false }, // signed out
            { tag: "queued", state: "queued", text: "Cancel download", enabled: true },
            { tag: "downloading", state: "downloading", text: "Cancel download", enabled: true },
            { tag: "failed", state: "failed", text: "Retry download", enabled: false }
        ]
    }
    function test_trackMenuFollowsTheDownload(data) {
        const m = shown(trackMenuComp, { track: tc.song, downloadState: data.state })
        const item = entry(m, data.text)
        verify(item !== null)
        compare(item.enabled, data.enabled)
    }

    function test_cardMenuByKind() {
        const album = shown(cardMenuComp, { card: { kind: "album", browseId: "MPREb_abc", artists: [{ id: "UCabcdefghijklmnopqrstuv", name: "Ann" }] } })
        verify(entry(album, "Play next").visible)
        verify(entry(album, "Add to queue").visible)
        verify(entry(album, "Go to artist").visible)
        verify(entry(album, "Copy link").visible)
        compare(album.itemId, "MPREb_abc")
        const playlist = shown(cardMenuComp, { card: { kind: "playlist", browseId: "VLPL123" } })
        compare(playlist.itemId, "PL123")
        verify(entry(playlist, "Copy link").visible)
        const artist = shown(cardMenuComp, { card: { kind: "artist", browseId: "UCabcdefghijklmnopqrstuv" } })
        verify(!entry(artist, "Play next").visible)
        verify(!entry(artist, "Go to artist").visible)
        verify(entry(artist, "Copy link").visible)
        entry(artist, "Open").triggered()
        compare(fakeRouter.last.page, "open")
        const mood = shown(cardMenuComp, { card: { kind: "mood", browseId: "FEmusic_moods_and_genres_category" } })
        verify(!entry(mood, "Copy link").visible)
    }

    function test_itemMenusNeedsAHost() {
        verify(ItemMenus.host === null)
        verify(!ItemMenus.openTrack(tc.song, tc, 0, 0))
        const host = createTemporaryObject(hostComp, tc)
        compare(ItemMenus.host, host)
        verify(ItemMenus.openTrack(tc.song, tc, 10, 10))
        // Song cards open the track menu, collections the card menu.
        verify(ItemMenus.openCard({ kind: "song", videoId: "dQw4w9WgXcQ", title: "S", artists: [] }, tc, 10, 10))
        verify(ItemMenus.openCard({ kind: "album", browseId: "MPREb_abc" }, tc, 10, 10))
        host.destroy()
        tryVerify(() => ItemMenus.host === null)
    }

    function test_rightClickOnARowOpensTheSharedMenu() {
        const host = createTemporaryObject(hostComp, tc)
        const row = createTemporaryObject(rowComp, tc)
        const spy = spyOn(row, "menuRequested")
        mouseClick(row, 100, 20, Qt.RightButton)
        compare(spy.count, 1)
        const menus = host.children.concat(host.data).filter(o => o && o.track !== undefined && o.popup !== undefined)
        verify(menus.length > 0)
        tryVerify(() => menus[0].visible)
        compare(menus[0].track.videoId, "dQw4w9WgXcQ")
        // ItemMenus passes a plain copy, never the delegate's model object.
        verify(menus[0].track.albumId === "MPREb_abc")
        menus[0].close()
        host.destroy()
    }

    // A playlist you own passes a remove action through the row: the menu offers it, and only then.
    function test_trackMenuOffersRemoveOnlyWithAnAction() {
        const plain = shown(trackMenuComp, { track: tc.song })
        verify(!entry(plain, "Remove from this playlist").visible)
        let removed = 0
        const own = shown(trackMenuComp, { track: tc.song, removeAction: () => ++removed })
        verify(entry(own, "Remove from this playlist").visible)
        entry(own, "Remove from this playlist").triggered()
        compare(removed, 1)
        plain.close()
        own.close()
        tryVerify(() => !plain.visible && !own.visible)

        const host = createTemporaryObject(hostComp, tc)
        const row = createTemporaryObject(rowComp, tc, { menuExtras: { remove: () => ++removed } })
        mouseClick(row, 100, 20, Qt.RightButton)
        const menus = host.children.concat(host.data).filter(o => o && o.track !== undefined && o.popup !== undefined)
        tryVerify(() => menus[0].visible)
        verify(entry(menus[0], "Remove from this playlist").visible)
        entry(menus[0], "Remove from this playlist").triggered()
        compare(removed, 2)
        menus[0].close()
        tryVerify(() => !menus[0].visible) // the exit transition ends before the next right-click
        // The next row without extras must not inherit the previous row's action.
        const other = createTemporaryObject(rowComp, tc)
        mouseClick(other, 100, 20, Qt.RightButton)
        tryVerify(() => menus[0].visible)
        verify(!entry(menus[0], "Remove from this playlist").visible)
        menus[0].close()
        host.destroy()
    }

    function test_cardsEmitMenuRequestsWithoutAHost() {
        const card = createTemporaryObject(cardComp, tc)
        const spy = spyOn(card, "menuRequested")
        mouseClick(card, 40, 40, Qt.RightButton)
        compare(spy.count, 1)
        compare(spy.signalArguments[0][0].browseId, "MPREb_abc")
    }

    function test_errorStateOffersRetry() {
        const e = createTemporaryObject(errorComp, tc)
        const spy = spyOn(e, "retry")
        verify(e.Accessible.name.indexOf("HTTP 500") >= 0)
        const button = e.children.find(c => c.text === "Retry")
        verify(button !== undefined)
        mouseClick(button)
        compare(spy.count, 1)
    }

    function test_regionUnavailableStateIsOffByDefault() {
        const row = createTemporaryObject(rowComp, tc)
        verify(!row.regionBlocked)
        verify(row.playable)
        verify(!PlayerBridge.isUnavailable("dQw4w9WgXcQ"))
    }

    function test_selectFollowsItsValue() {
        const s = createTemporaryObject(selectComp, tc)
        compare(s.currentIndex, 1)
        s.selectedValue = "a"
        compare(s.currentIndex, 0)
        s.selectedValue = "zzz"
        compare(s.currentIndex, -1)
    }

    function test_settingsPageBuildsAndUsesAllowlistedKeys() {
        const p = createTemporaryObject(settingsComp, tc)
        verify(p !== null)
        compare(AppSettings.value("playback.quality") !== undefined, true)
        verify(AppSettings.setValue("not.a.key", 1) !== "")
        verify(AppSettings.validateJamServerUrl("http://insecure.example") !== "")
        verify(AppSettings.validateJamServerUrl("wss://jam.example.org") === "")
        verify(AppSettings.logCategories().length > 5)
        verify(p.formatBytes(5 * 1024 * 1024).indexOf("5") === 0)
    }

    // 1.7.3: with no engine the account menu has no rows but still offers account settings.
    Component { id: accountMenuComp; AccountMenu {} }
    function test_accountMenuOffersSettingsWithoutAnEngine() {
        const m = shown(accountMenuComp, {})
        compare(EngineBridge.accounts.length, 0)
        const settings = entry(m, "Account settings")
        verify(settings !== null)
        const spy = spyOn(m, "settingsRequested")
        settings.triggered()
        compare(spy.count, 1)
        verify(!entry(m, "Loading accounts…").visible)
    }

    // v13: the "Default" marker in the account menu is the design MenuItem's badge.
    Component { id: badgeItemComp; MenuItem { text: "Ann"; iconName: "person" } }
    // ADR-0232: menus are solid like the Jam and Devices panels; nothing shows through them.
    function test_contextMenuIsSolid() {
        const menu = createTemporaryObject(plainMenuComp, tc)
        verify(menu.background.solid)
        compare(menu.background.color.a, 1)
    }
    Component { id: plainMenuComp; ContextMenu { MenuItem { text: "One" } } }

    function test_menuItemBadgeShowsOnlyWhenSet() {
        const item = createTemporaryObject(badgeItemComp, tc)
        const badge = findChild(item, "menuItemBadge")
        verify(badge !== null)
        verify(!badge.visible)
        item.badge = "Default"
        verify(badge.visible)
        verify(badge.width > 0)
    }

    // v13: with no engine there is no default account, so "Clear default" stays hidden.
    function test_settingsHasNoDefaultAccountWithoutAnEngine() {
        const p = createTemporaryObject(settingsComp, tc)
        verify(!EngineBridge.hasDefaultAccount)
        compare(EngineBridge.defaultAccountName, "")
        const clear = findChild(p, "clearDefaultButton")
        verify(clear !== null)
        verify(!clear.visible)
        compare(clear.Accessible.name, "Clear the default account")
    }
}
