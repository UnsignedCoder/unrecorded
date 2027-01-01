import QtQuick
import QtQuick.Templates as T
import QtTest
import YtmDesktop

// The phone's Settings (14.6.6) and error UX (14.6.8): the grouped categories and what they hide,
// the category pages and their settings, the choice and confirm sheets, Themes (previews, follow
// the system, import through MobilePlatform), History (deferred delete with Undo), Liner Notes
// (no AI card), About (the signing certificate), the snackbar's action colour, the banners and the
// retry pattern, and 200 % font. No engine, no network: History and Liner Notes get fixtures.
TestCase {
    id: tc
    name: "MobileSettings"
    width: 412
    height: 915
    visible: true
    when: windowShown

    Component {
        id: shellComp
        MShell {
            width: tc.width
            height: tc.height
            accountName: "Alex"
            offline: false
            player: MDemoPlayer { queue: [{ title: "Paper Lanterns", artistsText: "Ivy Marlowe", tint: "#7a4b9e" }] }
        }
    }
    Component { id: listeningComp; MDemoListening {} }
    Component { id: spyComp; SignalSpy {} }
    function spyOn(target, signalName) { return createTemporaryObject(spyComp, tc, { target: target, signalName: signalName }) }

    function init() {
        MobilePlatform.simulate({ reset: true }) // a dark system, whatever this PC's mode is
        AppSettings.setValue("ui.motion.enabled", false) // instant transitions: this file tests behaviour, tst_mobile_shell the motion
    }
    function cleanup() {
        MobilePlatform.simulate({ reset: true })
        MOverlays.closeAll()
        ThemeManager.followSystem = false
        ThemeManager.apply("builtin:default")
        AppSettings.setValue("downloads.wifi_only", true)
        AppSettings.setValue("network.mobile_quality", "normal")
        AppSettings.setValue("mobile.haptics", true)
        AppSettings.setValue("playback.crossfade_seconds", 0)
    }
    function makeShell(props) {
        const shell = createTemporaryObject(shellComp, tc, props || {})
        verify(shell)
        tryVerify(() => shell.currentPage !== null)
        frames()
        return shell
    }
    /** Lets a couple of frames go by so layouts are polished. (waitForRendering waits its full
     *  5 s timeout when nothing changes on screen, which made this file take minutes.) */
    function frames() { wait(50) }
    function settled(shell) { tryVerify(() => !shell.currentStack.animating) }
    function sheetSettled(sheet) {
        const panel = findChild(sheet, "sheetPanel")
        tryVerify(() => Math.abs(panel.y - sheet.restY) < 1)
        frames() // the rows are laid out (with motion off nothing else waits a frame)
    }
    function go(shell, page, props) {
        shell.navigator.go(page, props || {})
        settled(shell)
        frames()
        return shell.currentPage
    }
    function visibleItems(root) {
        const out = []
        const walk = item => {
            if (!item || !item.visible || item.opacity === 0)
                return
            out.push(item)
            for (let i = 0; i < item.children.length; ++i)
                walk(item.children[i])
        }
        walk(root)
        return out
    }
    function texts(root) { return visibleItems(root).filter(i => i instanceof Text).map(i => i.text) }
    function contrast(a, b) {
        const lum = c => {
            const f = v => v <= 0.04045 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4)
            return 0.2126 * f(c.r) + 0.7152 * f(c.g) + 0.0722 * f(c.b)
        }
        const la = lum(a), lb = lum(b)
        return (Math.max(la, lb) + 0.05) / (Math.min(la, lb) + 0.05)
    }

    // --- The root page ---
    function test_rootListsPhoneCategoriesAndHidesTheDesktopOnes() {
        const shell = makeShell()
        const page = go(shell, "settings", { title: "Settings" })
        for (const key of ["account", "playback", "data", "appearance", "haptics", "jam", "history", "liner", "about"])
            verify(findChild(page, "settings_" + key), key)
        const shown = texts(page).join("|")
        for (const hidden of ["AI", "MCP", "Visualizer", "Windows", "Discord", "Keyboard shortcuts", "Logs", "Developer", "Output device", "Spotify"])
            verify(shown.indexOf(hidden) < 0, hidden + " is desktop-only and hidden on the phone")
        // The summaries say what is set.
        compare(findChild(page, "settings_haptics").subtitle, "On")
        verify(findChild(page, "settings_data").subtitle.indexOf("Wi-Fi only") >= 0)
    }

    function test_categoryOpensItsOwnPageAndBackReturns() {
        const shell = makeShell()
        const root = go(shell, "settings", { title: "Settings" })
        mouseClick(findChild(root, "settings_data"))
        settled(shell)
        const page = shell.currentPage
        compare(page.section, "data")
        compare(page.title, "Data and downloads")
        verify(findChild(page, "section_data"))
        // Back (the key routing itself is tst_mobile_shell's; a key press needs an active window).
        compare(shell.goBack(), "page")
        tryCompare(shell, "currentPage", root)
    }

    // --- Data and downloads ---
    function test_dataSwitchesAndChoicesSave() {
        const shell = makeShell()
        const page = go(shell, "settingsSection", { section: "data", title: "Data and downloads" })
        const wifi = findChild(page, "set_wifiOnly")
        verify(wifi.checked)
        mouseClick(wifi)
        compare(AppSettings.value("downloads.wifi_only"), false)
        verify(!wifi.checked)
        // A choice row shows the value and opens the shell's choice sheet.
        const quality = findChild(page, "set_mobileQuality")
        compare(quality.subtitle, "Normal")
        mouseClick(quality)
        verify(shell.choiceSheet.opened)
        sheetSettled(shell.choiceSheet)
        const low = findChild(shell.choiceSheet, "choice_low")
        verify(low)
        compare(findChild(shell.choiceSheet, "choice_normal").Accessible.checked, true)
        mouseClick(low)
        verify(!shell.choiceSheet.opened)
        compare(AppSettings.value("network.mobile_quality"), "low")
        compare(quality.subtitle, "Low")
        // Back closes the sheet without a change.
        mouseClick(quality)
        sheetSettled(shell.choiceSheet)
        compare(shell.goBack(), "overlay")
        verify(!shell.choiceSheet.opened)
        compare(AppSettings.value("network.mobile_quality"), "low")
    }

    function test_crossfadeChoiceInPlayback() {
        const shell = makeShell()
        const page = go(shell, "settingsSection", { section: "playback", title: "Playback" })
        const row = findChild(page, "set_crossfade")
        compare(row.subtitle, "Off")
        mouseClick(row)
        sheetSettled(shell.choiceSheet)
        mouseClick(findChild(shell.choiceSheet, "choice_6"))
        compare(AppSettings.value("playback.crossfade_seconds"), 6)
        compare(row.subtitle, "6 seconds")
    }

    function test_destructiveActionsAskFirst() {
        const shell = makeShell()
        let ran = 0
        verify(!MobilePlatform.obscuredTouchFilter)
        shell.confirmSheet.ask({ title: "Clear the audio cache?", body: "Songs you played are deleted.", acceptText: "Clear", destructive: true, onAccepted: () => ran++ })
        verify(shell.confirmSheet.opened)
        verify(MobilePlatform.obscuredTouchFilter, "no tapjacking while a confirmation is open (ADR-0325)")
        sheetSettled(shell.confirmSheet)
        mouseClick(findChild(shell.confirmSheet, "confirmCancel"))
        verify(!shell.confirmSheet.opened)
        verify(!MobilePlatform.obscuredTouchFilter)
        compare(ran, 0)
        shell.confirmSheet.ask({ title: "Clear?", acceptText: "Clear", onAccepted: () => ran++ })
        keyClick(Qt.Key_Escape)
        compare(ran, 0, "Back cancels")
        shell.confirmSheet.ask({ title: "Clear?", acceptText: "Clear", onAccepted: () => ran++ })
        sheetSettled(shell.confirmSheet)
        compare(findChild(shell.confirmSheet, "confirmAccept").text, "Clear")
        mouseClick(findChild(shell.confirmSheet, "confirmAccept"))
        compare(ran, 1)
        // The page asks through the shell (sign out stays untouched here: never signs anything in or out).
        const page = go(shell, "settingsSection", { section: "data", title: "Data and downloads" })
        const asked = spyOn(page, "confirmRequested")
        page.confirmRequested({ title: "x", onAccepted: () => {} })
        compare(asked.count, 1)
        verify(shell.confirmSheet.opened)
    }

    // --- Haptics ---
    function test_hapticsSwitchTurnsThemOff() {
        const shell = makeShell()
        const page = go(shell, "settingsSection", { section: "haptics", title: "Haptics" })
        const sw = findChild(page, "set_haptics")
        verify(sw.checked)
        mouseClick(sw)
        compare(AppSettings.value("mobile.haptics"), false)
        verify(!MobilePlatform.hapticsEnabled)
        verify(!MobilePlatform.haptic("confirm"))
        mouseClick(sw)
        verify(MobilePlatform.hapticsEnabled)
    }

    // --- Themes ---
    function test_themesPageShowsPreviewsAndApplies() {
        const shell = makeShell()
        const page = go(shell, "themes", { title: "Themes" })
        for (const id of ["builtin:default", "builtin:amoled", "builtin:nord", "builtin:catppuccin_mocha", "builtin:daylight"])
            verify(findChild(page, "themeCard_" + id), id)
        verify(!findChild(page, "themeCard_builtin:system"), "no dynamic colour on the desktop")
        const daylight = findChild(page, "themeCard_builtin:daylight")
        verify(daylight.Accessible.name.indexOf("light theme") >= 0)
        verify(daylight.width >= 140 && daylight.height >= MTokens.touchTarget)
        mouseClick(daylight)
        compare(ThemeManager.currentId, "builtin:daylight")
        verify(daylight.Accessible.checked)
        verify(contrast(Theme.textPrimary, Theme.background) >= 4.5)
        // Two columns at least, even on a narrow phone.
        verify(page.columns >= 2)
    }

    function test_followSystemPicksLightAndDarkSlots() {
        const shell = makeShell()
        const page = go(shell, "themes", { title: "Themes" })
        ThemeManager.apply("builtin:nord")
        mouseClick(findChild(page, "themesFollowSystem"))
        verify(ThemeManager.followSystem)
        compare(ThemeManager.darkThemeId, "builtin:nord")
        compare(ThemeManager.lightThemeId, "builtin:daylight") // Android 11: no System colours
        MobilePlatform.simulate({ darkMode: false })
        compare(ThemeManager.currentId, "builtin:daylight")
        // Choosing a dark theme in light mode only changes the dark slot.
        mouseClick(findChild(page, "themeCard_builtin:amoled"))
        compare(ThemeManager.darkThemeId, "builtin:amoled")
        compare(ThemeManager.currentId, "builtin:daylight")
        MobilePlatform.simulate({ darkMode: true })
        compare(ThemeManager.currentId, "builtin:amoled")
        // Android 12+: System colours become the light theme.
        MobilePlatform.simulate({ apiLevel: 33, seed: "#3b6ea5", darkMode: false })
        compare(ThemeManager.lightThemeId, "builtin:system")
        compare(ThemeManager.currentId, "builtin:system")
        verify(findChild(page, "themeCard_builtin:system"))
    }

    function test_importGoesThroughThePlatformPicker() {
        const shell = makeShell()
        const page = go(shell, "themes", { title: "Themes" })
        const picked = spyOn(MobilePlatform, "filePicked")
        // A simulated pick of a file that isn't a theme: refused, said in a snackbar.
        MobilePlatform.simulate({ pickedFile: "file:///C:/does-not-exist/nope.ytmtheme" })
        mouseClick(findChild(page, "importTheme"))
        tryCompare(picked, "count", 1)
        compare(picked.signalArguments[0][0], "theme")
        tryVerify(() => shell.snackbar.shown)
        verify(shell.snackbar.text.indexOf("Couldn't import") === 0)
        verify(!MobilePlatform.pickingFile)
    }

    // --- The snackbar action (ADR-0317) ---
    function test_snackbarActionUsesTheInverseAccentOnEveryBuiltIn() {
        const shell = makeShell() // one shell for every theme: a shell costs seconds to build
        for (const id of ["builtin:default", "builtin:amoled", "builtin:nord", "builtin:catppuccin_mocha", "builtin:daylight"]) {
            verify(ThemeManager.apply(id))
            shell.showToast("Removed Paper Lanterns", "Undo", () => {})
            const action = findChild(shell, "snackbarAction")
            tryVerify(() => action.visible)
            compare(action.contentColor, Theme.inverseAccent, id)
            const plate = findChild(shell, "snackbar")
            verify(contrast(action.contentColor, plate.color) >= 4.5, id + " " + contrast(action.contentColor, plate.color))
            verify(action.contentColor.hslSaturation > 0.2, "not grey on " + id)
        }
    }

    // --- History ---
    function test_historyGroupsByDayAndUndoesASwipe() {
        const shell = makeShell()
        const demo = createTemporaryObject(listeningComp, tc)
        const page = go(shell, "history", { title: "History", fixture: demo.history, stats: demo.stats })
        const list = findChild(page, "historyList")
        verify(list.visible)
        compare(list.count, 8)
        // This year's numbers from Liner Notes, without the AI card.
        verify(findChild(page, "historyStats").visible)
        compare(page.statCards.length, 3)
        // Swipe away, then Undo: nothing was deleted.
        list.itemAtIndex(0).remove()
        tryVerify(() => page.pendingId === "p1")
        verify(shell.snackbar.shown)
        compare(shell.snackbar.actionText, "Undo")
        shell.snackbar.act()
        compare(page.pendingId, "")
        compare(demo.history.count, 8)
        compare(demo.removed.length, 0)
        // Swipe away and let the snackbar go: now it is deleted.
        tryVerify(() => list.itemAtIndex(1) !== null)
        list.itemAtIndex(1).remove()
        tryVerify(() => page.pendingId === "p2")
        shell.snackbar.hide()
        compare(demo.history.count, 7)
        compare(demo.removed.length, 1)
        // A tap plays from there.
        mouseClick(findChild(list.itemAtIndex(0), "historyRow_0"))
        compare(demo.played[0], "p1")
    }

    function test_historyClearAllAsksAndShowsTheEmptyState() {
        const shell = makeShell()
        const demo = createTemporaryObject(listeningComp, tc)
        const page = go(shell, "history", { title: "History", fixture: demo.history, stats: [] })
        mouseClick(findChild(page, "historyClearAll"))
        verify(shell.confirmSheet.opened)
        sheetSettled(shell.confirmSheet)
        mouseClick(findChild(shell.confirmSheet, "confirmAccept"))
        compare(demo.history.count, 0)
        tryVerify(() => findChild(page, "historyEmpty").visible)
    }

    function test_historyErrorOffersRetry() {
        const shell = makeShell()
        const demo = createTemporaryObject(listeningComp, tc)
        demo.history.clear()
        demo.history.error = "The listening history couldn't be read."
        const page = go(shell, "history", { title: "History", fixture: demo.history, stats: [] })
        const error = findChild(page, "historyError")
        tryVerify(() => error.visible)
        mouseClick(findChild(error, "errorRetry"))
        compare(demo.history.error, "")
        tryCompare(demo.history, "count", 8)
        tryVerify(() => findChild(page, "historyList").visible)
    }

    // --- Liner Notes ---
    function test_linerNotesPagesCardsWithoutTheAiNarrative() {
        const shell = makeShell()
        const demo = createTemporaryObject(listeningComp, tc)
        const page = go(shell, "liner", { title: "Liner Notes", fixture: demo.liner })
        compare(page.cards.length, 6)
        verify(page.cards.every(c => c.kind !== "narrative"))
        const pager = findChild(page, "linerPager")
        tryCompare(pager, "count", 6)
        compare(pager.currentIndex, 0)
        mouseClick(findChild(page, "linerNextCard"))
        compare(pager.currentIndex, 1)
        verify(pager.Accessible.name.indexOf("card 2 of 6") >= 0)
        pager.a11yActions.find(a => a.name === "Previous card").run()
        compare(pager.currentIndex, 0)
        verify(!findChild(page, "linerPrevCard").enabled)
        // The year switcher; no future years.
        compare(findChild(page, "linerYear").text, "2026")
        mouseClick(findChild(page, "linerPrevYear"))
        compare(demo.liner.year, 2025)
        verify(findChild(page, "linerNextYear").enabled)
    }

    // --- About ---
    function test_aboutShowsVersionAndCertificatePlaceholder() {
        const shell = makeShell()
        const page = go(shell, "about", { title: "About" })
        verify(findChild(page, "aboutVersion").text.indexOf(AppSettings.appVersion) > 0)
        verify(!findChild(page, "aboutCertificate").visible, "no certificate off Android")
        verify(findChild(page, "aboutCertificateNote").text.indexOf("not available in this build") >= 0)
        MobilePlatform.simulate({ signingCertificate: "AB:CD:EF:01:23:45:67:89:AB" })
        verify(findChild(page, "aboutCertificate").visible)
        compare(findChild(page, "aboutCertificate").text, "AB:CD:EF:01 23:45:67:89 AB")
        // The diagnostic bundle is the phone's (ADR-0323); the desktop has Help > Diagnostics.
        verify(!findChild(page, "aboutShareDiagnostics").visible, "no phone bundle off Android")
        verify(!MobilePlatform.shareDiagnosticBundle())
        compare(MobilePlatform.crashReports().length, 0)
    }

    // --- 14.6.8: banners ---
    function test_offlineBannerPushesThePageDown() {
        const shell = makeShell()
        const page = shell.currentPage
        const banner = shell.offlineBanner
        verify(!banner.visible)
        const before = page.mapToItem(shell, 0, 0).y
        shell.offline = true
        tryVerify(() => banner.height >= MTokens.touchTarget)
        compare(banner.Accessible.role, Accessible.StatusBar)
        verify(banner.text.indexOf("offline") > 0)
        tryVerify(() => page.mapToItem(shell, 0, 0).y >= before + MTokens.touchTarget - 1, 2000, "the page moves down, not under it")
        shell.offline = false
        tryVerify(() => !banner.visible)
    }

    function test_engineAndSettingsToastsBecomeSnackbars() {
        const shell = makeShell()
        EngineBridge.showToast("Saved")
        tryVerify(() => shell.snackbar.shown)
        compare(shell.snackbar.text, "Saved")
    }

    // --- Big fonts and landscape ---
    function fontScaleViews() {
        return [
            { tag: "root", go: ["settings", { title: "Settings" }] },
            { tag: "data", go: ["settingsSection", { section: "data", title: "Data and downloads" }] },
            { tag: "appearance", go: ["settingsSection", { section: "appearance", title: "Appearance" }] },
            { tag: "account", go: ["settingsSection", { section: "account", title: "Account" }] },
            { tag: "themes", go: ["themes", { title: "Themes" }] },
            { tag: "about", go: ["about", { title: "About" }] },
            { tag: "history", go: ["history", { title: "History" }], fixture: true },
            { tag: "choice", go: ["settingsSection", { section: "data", title: "Data and downloads" }], choice: "set_mobileQuality" }
        ]
    }
    function test_fontScale200HasNoClippedText() {
        MobilePlatform.simulate({ fontScale: 2.0 })
        const shell = makeShell() // one shell, every view pushed on it in turn
        for (const data of fontScaleViews())
            checkFontScaleView(shell, data)
    }
    function checkFontScaleView(shell, data) {
        const props = Object.assign({}, data.go[1])
        if (data.fixture) {
            const demo = createTemporaryObject(listeningComp, tc)
            props.fixture = demo.history
            props.stats = demo.stats
        }
        const page = go(shell, data.go[0], props)
        let root = page // the page, not the whole shell: the pages below and the bars are tst_mobile_shell's
        if (data.choice) {
            mouseClick(findChild(page, data.choice))
            sheetSettled(shell.choiceSheet)
            root = shell.choiceSheet
        }
        let count = 0
        for (const item of visibleItems(root)) {
            if (!(item instanceof Text) || item.text === "")
                continue
            const p = item.mapToItem(shell, 0, 0)
            if (p.x >= shell.width || p.y >= shell.height || p.x + item.width <= 0 || p.y + item.height <= 0)
                continue
            count += 1
            tryVerify(() => !item.truncated || item.maximumLineCount > 1 && item.lineCount === item.maximumLineCount,
                      1000, `"${item.text}" is cut off (${data.tag})`)
            tryVerify(() => item.contentHeight <= item.height + 1 || item.wrapMode !== Text.NoWrap && item.height === 0,
                      1000, `"${item.text}" is ${item.contentHeight} tall in ${item.height} (${data.tag})`)
        }
        verify(count >= 3, "checked " + count + " texts (" + data.tag + ")")
        for (const item of visibleItems(root)) {
            if (item instanceof T.AbstractButton && item.enabled && item.width > 0)
                verify(item.width >= 47.5 && item.height >= 47.5, `${item.objectName || item.text} at 200 % (${data.tag})`)
        }
        if (data.choice)
            compare(shell.goBack(), "overlay")
    }

    function test_landscapeUsesTheRailAndKeepsSettingsReachable() {
        const shell = makeShell({ width: 915, height: 412 })
        verify(shell.useRail)
        const page = go(shell, "settingsSection", { section: "data", title: "Data and downloads" })
        const list = findChild(page, "settingsSectionList")
        verify(list.contentHeight > list.height, "scrolls in landscape")
        const themes = go(shell, "themes", { title: "Themes" })
        verify(themes.columns >= 3, "more columns when wide")
        // Liner Notes: the card keeps the full height beside the controls, not a stamp above them.
        const demo = createTemporaryObject(listeningComp, tc)
        const liner = go(shell, "liner", { title: "Liner Notes", fixture: demo.liner })
        verify(liner.wide)
        const pager = findChild(liner, "linerPager")
        tryCompare(pager, "count", 6)
        const card = pager.currentCard
        verify(card.height * card.scale >= pager.height * 0.9, `${card.height * card.scale} of ${pager.height}`)
        const share = findChild(liner, "linerShare")
        verify(share.mapToItem(liner, 0, 0).x >= pager.width, "the buttons sit beside the card")
    }
}
