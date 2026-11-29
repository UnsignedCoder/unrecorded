import QtQuick
import QtTest
import YtmDesktop

// The Jam UI (10.7) without an engine: the lobby, a deep-linked join, the reaction cap.
Item {
    id: stage
    width: 1000
    height: 700

TestCase {
    id: tc
    name: "Jam"
    when: windowShown
    width: 1000
    height: 700

    QtObject {
        id: fakeRouter
        property var current: ({ page: "jam", props: {} })
        property string lastPage: ""
        function go(page, props) { lastPage = page }
    }

    Component { id: pageComponent; JamPage { width: 1000; height: 700; router: fakeRouter } }
    Component { id: buttonComponent; JamButton { x: 480; y: 600 } }
    Component { id: fullScreenPlayerComponent; FullScreenPlayer { y: 600; width: 900 } }
    Component { id: layerComponent; JamReactionLayer { width: 400; height: 400 } }

    function findByText(item, text) {
        if (item.text === text)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByText(item.children[i], text)
            if (found)
                return found
        }
        return null
    }

    function test_lobbyShowsWhenNotInAJam() {
        const page = createTemporaryObject(pageComponent, tc)
        verify(page)
        verify(!Jam.active)
        verify(findByText(page, qsTr("Start a Jam")) !== null)
        verify(findByText(page, qsTr("Join a Jam")) !== null)
    }

    function test_deepLinkPrefillsButNeverJoins() {
        const page = createTemporaryObject(pageComponent, tc, { joinToken: "2flzG2b_lvlpJcFGnwALMA" })
        verify(page)
        const field = findByText(page, "unrecorded://jam/2flzG2b_lvlpJcFGnwALMA")
        verify(field !== null, "the join field is prefilled")
        verify(!field.error)
        compare(Jam.connection, "idle") // nothing happened without a click
    }

    function test_joinFieldValidates() {
        compare(Jam.validateJoinInput("unrecorded://jam/2flzG2b_lvlpJcFGnwALMA"), "")
        verify(Jam.validateJoinInput("nope") !== "")
        compare(Jam.reactionSet.length, 12)
    }

    function test_serverLineStrings() {
        // ADR-0190: no Jam, no server line state.
        compare(Jam.serverTrust, "")
        compare(Jam.serverKeyFingerprint, "")
    }

    function test_reactionsAreCapped() {
        const fl = createTemporaryObject(layerComponent, tc)
        verify(fl)
        for (let i = 0; i < 40; ++i)
            fl.spawn(Jam.reactionSet[i % 12], 5)
        // Repeater children plus the Repeater itself; never more than maxFloating floaters.
        verify(fl.children.length - 1 <= fl.maxFloating)
    }

    // Start a Jam from the player (2026-11-28).
    function test_playerJamButtonOpensTheStartPanel() {
        const jam = createTemporaryObject(buttonComponent, stage)
        verify(jam)
        compare(jam.button.objectName, "playerJam")
        compare(jam.button.toolTip, qsTr("Start a Jam"))
        verify(!jam.button.active)
        mouseClick(jam.button)
        tryVerify(() => jam.panel.opened)
        verify(findByText(jam.panel.contentItem, qsTr("Start a Jam")) !== null)
        // Above the button, inside the window.
        verify(jam.panel.y < 0)
        mouseClick(jam.button)
        tryVerify(() => !jam.panel.opened)
        compare(Jam.connection, "idle") // opening the panel never starts anything
    }

    function test_fullScreenPlayerHasTheJamButton() {
        const player = createTemporaryObject(fullScreenPlayerComponent, stage)
        verify(player)
        verify(player.jamButton.visible)
        verify(!player.interacting)
        player.jamButton.panel.open()
        tryVerify(() => player.jamButton.panel.opened)
        verify(player.interacting, "the bar stays shown while the Jam panel is open")
        player.jamButton.panel.close()
    }

    // 1.0.1: the Jam and Devices panels were see-through (a 92 % tint and no backdrop blur).
    // Over a white page, a pixel inside the panel must be the opaque material, not lighter.
    Component { id: whitePage; Rectangle { width: 1200; height: 760; color: "white"; z: -1 } }
    function opaqueMaterial() {
        const b = Theme.background, t = Theme.tooltip
        const base = Qt.rgba(b.r, b.g, b.b, 1)
        const m = Qt.tint(base, t)
        return Qt.rgba(m.r, m.g, m.b, 1)
    }
    function verifyPanelIsSolid(popup) {
        tryVerify(() => popup.opened)
        wait(Theme.motion.normal + 100) // the enter transition has finished
        verify(popup.background.solid, "solid material")
        compare(popup.background.color.a, 1)
        const img = grabImage(stage)
        const s = img.width / stage.width
        const p = popup.background.mapToItem(stage, popup.background.width / 2, 5)
        const c = img.pixel(Math.round(p.x * s), Math.round(p.y * s))
        const want = opaqueMaterial()
        verify(Math.abs(c.r - want.r) < 0.03 && Math.abs(c.g - want.g) < 0.03 && Math.abs(c.b - want.b) < 0.03,
               "nothing shows through: got " + c + ", want " + want)
    }

    function test_jamPanelIsSolid() {
        createTemporaryObject(whitePage, stage)
        const jam = createTemporaryObject(buttonComponent, stage)
        jam.panel.open()
        verifyPanelIsSolid(jam.panel)
        jam.panel.close()
    }
}
}
