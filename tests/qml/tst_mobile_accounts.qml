import QtQuick
import QtTest
import YtmDesktop

// The phone's account sheet (14.4.2): the session's accounts (1.7.3 switching), the default
// account (1.7.4), remove and add back, add another account, and signed out, Sign in and (Android)
// Import cookies.txt (14.4.3). Made-up rows fed straight into the sheet: no engine, no network.
TestCase {
    id: tc
    name: "MobileAccounts"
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
            player: MDemoPlayer { queue: [{ title: "Paper Lanterns", artistsText: "Ivy Marlowe" }] }
        }
    }
    Component { id: spyComp; SignalSpy {} }
    function spyOn(target, signalName) { return createTemporaryObject(spyComp, tc, { target: target, signalName: signalName }) }

    readonly property var rows: [
        { name: "Alex", handle: "@alex", selected: true, brand: false, isDefault: true, canBeDefault: true, canRemove: false },
        { name: "Alex Records", handle: "@alexrecords", selected: false, brand: true, isDefault: false, canBeDefault: true, canRemove: true },
        { name: "Sam", handle: "", selected: false, brand: false, isDefault: false, canBeDefault: true, canRemove: true },
        { name: "Old Band", handle: "", selected: false, brand: true, removed: true }
    ]

    function initTestCase() {
        verify(ytmFixtures.install({}))
    }
    function cleanupTestCase() {
        ytmFixtures.clear()
    }
    function init() {
        AppSettings.setValue("ui.motion.enabled", false)
    }
    function cleanup() {
        AppSettings.setValue("ui.motion.enabled", true)
        MobilePlatform.simulate({ reset: true })
        MOverlays.closeAll()
    }
    function sheetSettled(sheet) {
        const panel = findChild(sheet, "sheetPanel")
        tryVerify(() => Math.abs(panel.y - sheet.restY) < 1)
    }
    function makeShell(signedIn) {
        const shell = createTemporaryObject(shellComp, tc)
        verify(shell)
        tryVerify(() => shell.currentPage !== null)
        const sheet = shell.accountSheet
        sheet.signedIn = signedIn
        sheet.accounts = signedIn ? rows : []
        sheet.switching = false
        sheet.open(null)
        verify(sheet.opened)
        // The rows lay out on the next frames: wait until the panel has grown to hold them.
        waitForRendering(shell)
        tryVerify(() => findChild(sheet, "sheetPanel").height > 300)
        sheetSettled(sheet)
        return shell
    }
    function shown(item) { return item !== null && item.visible && item.height > 0 }

    function test_listsTheSessionsAccounts() {
        const sheet = makeShell(true).accountSheet
        compare(sheet.shownAccounts.length, 3)
        compare(sheet.removedAccounts.length, 1)
        const current = findChild(sheet, "accountRow_0")
        verify(shown(current))
        verify(findChild(current, "currentAccountCheck"), "the current account has a check")
        verify(current.subtitle.indexOf("Default") >= 0, "the default account says so")
        verify(current.Accessible.name.indexOf("current account") >= 0)
        const brand = findChild(sheet, "accountRow_1")
        verify(shown(brand))
        verify(!findChild(brand, "currentAccountCheck"))
        verify(brand.subtitle.indexOf("Brand account") >= 0)
        verify(brand.subtitle.indexOf("@alexrecords") >= 0)
        verify(brand.subtitle.indexOf("Default") < 0)
        compare(brand.Accessible.name, "Switch to Alex Records")
        verify(!findChild(sheet, "accountRow_3"), "a removed account isn't a switch row")
        const removed = findChild(sheet, "removedRow_3")
        verify(shown(removed))
        verify(removed.dimmed)
        verify(shown(findChild(sheet, "account_add")))
        verify(!shown(findChild(sheet, "account_signin")))
        verify(!shown(findChild(sheet, "account_cookies")))
        verify(shown(findChild(sheet, "account_settings")), "the other destinations stay")
    }

    function test_tapSwitchesButNotToTheCurrentAccount() {
        const sheet = makeShell(true).accountSheet
        const spy = spyOn(sheet, "switchRequested")
        mouseClick(findChild(sheet, "accountRow_0"))
        compare(spy.count, 0, "tapping the current account does nothing")
        mouseClick(findChild(sheet, "accountRow_2"))
        compare(spy.count, 1)
        compare(spy.signalArguments[0][0], 2)
    }

    function test_switchingDisablesTheRows() {
        const sheet = makeShell(true).accountSheet
        const spy = spyOn(sheet, "switchRequested")
        sheet.switching = true
        verify(!findChild(sheet, "accountRow_1").enabled)
        verify(!findChild(sheet, "account_add").enabled)
        mouseClick(findChild(sheet, "accountRow_1"))
        compare(spy.count, 0)
    }

    function test_restoreAndAddAccount() {
        const sheet = makeShell(true).accountSheet
        const restore = spyOn(sheet, "restoreRequested")
        const add = spyOn(sheet, "addAccountRequested")
        mouseClick(findChild(sheet, "removedRow_3"))
        compare(restore.count, 1)
        compare(restore.signalArguments[0][0], 3)
        mouseClick(findChild(sheet, "account_add"))
        compare(add.count, 1)
    }

    function test_defaultAccountActions() {
        const shell = makeShell(true)
        const sheet = shell.accountSheet
        const actions = spyOn(sheet, "accountActionsRequested")
        // The current default: "Clear default", no remove (the account in use).
        const row0 = findChild(sheet, "accountRow_0")
        verify(row0.showMore)
        row0.moreRequested(row0)
        compare(actions.count, 1)
        compare(actions.signalArguments[0][0], 0)
        verify(shell.choiceSheet.opened)
        sheetSettled(shell.choiceSheet)
        verify(findChild(shell.choiceSheet, "choice_clearDefault"))
        verify(!findChild(shell.choiceSheet, "choice_setDefault"))
        verify(!findChild(shell.choiceSheet, "choice_remove"))
        keyClick(Qt.Key_Escape)
        verify(!shell.choiceSheet.opened)
        // Another account: "Set as default" and "Remove from Unrecorded".
        shell.openAccountActions(1, null)
        verify(shell.choiceSheet.opened)
        sheetSettled(shell.choiceSheet)
        verify(findChild(shell.choiceSheet, "choice_setDefault"))
        verify(!findChild(shell.choiceSheet, "choice_clearDefault"))
        verify(findChild(shell.choiceSheet, "choice_remove"))
        mouseClick(findChild(shell.choiceSheet, "choice_setDefault")) // no engine here: the bridge ignores it
        verify(!shell.choiceSheet.opened)
    }

    function test_removeAsksFirst() {
        const shell = makeShell(true)
        shell.openAccountActions(2, null)
        sheetSettled(shell.choiceSheet)
        mouseClick(findChild(shell.choiceSheet, "choice_remove"))
        verify(shell.confirmSheet.opened, "remove is confirmed first")
        sheetSettled(shell.confirmSheet)
        compare(findChild(shell.confirmSheet, "confirmAccept").text, "Remove")
        verify(findChild(shell.confirmSheet, "confirmBody").text.indexOf("Sam") >= 0)
        mouseClick(findChild(shell.confirmSheet, "confirmCancel"))
        verify(!shell.confirmSheet.opened)
    }

    function test_noActionsForAPlainRow() {
        const shell = makeShell(true)
        shell.accountSheet.accounts = [{ name: "Only", selected: true }]
        const only = findChild(shell.accountSheet, "accountRow_0")
        verify(!only.showMore)
        shell.openAccountActions(0, null)
        verify(!shell.choiceSheet.opened, "nothing to offer, no empty sheet")
        shell.openAccountActions(7, null)
        verify(!shell.choiceSheet.opened)
    }

    function test_signedOutOffersSignInAndCookies() {
        const sheet = makeShell(false).accountSheet
        compare(sheet.shownAccounts.length, 0)
        verify(!findChild(sheet, "accountRow_0"))
        verify(!shown(findChild(sheet, "account_add")))
        verify(shown(findChild(sheet, "account_signin")))
        compare(EngineBridge.canImportCookies, Qt.platform.os === "android")
        sheet.canImportCookies = false
        verify(!shown(findChild(sheet, "account_cookies")), "no cookies.txt import off Android")
        sheet.canImportCookies = true
        verify(shown(findChild(sheet, "account_cookies")))
        waitForRendering(sheet)
        sheetSettled(sheet)
        const signIn = spyOn(sheet, "signInRequested")
        const cookies = spyOn(sheet, "importCookiesRequested")
        mouseClick(findChild(sheet, "account_cookies"))
        compare(cookies.count, 1)
        tryVerify(() => !sheet.opened, 2000, "the shell closes the sheet for the sign-in screen")
        sheet.open(null)
        waitForRendering(sheet)
        sheetSettled(sheet)
        mouseClick(findChild(sheet, "account_signin"))
        compare(signIn.count, 1)
    }

    function test_rowsIgnoreAccountsWhenSignedOut() {
        const sheet = makeShell(false).accountSheet
        sheet.accounts = rows
        compare(sheet.shownAccounts.length, 0, "a stale list doesn't show once signed out")
        compare(sheet.removedAccounts.length, 0)
    }
}
