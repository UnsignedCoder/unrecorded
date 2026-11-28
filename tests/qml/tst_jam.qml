import QtQuick
import QtTest
import YtmDesktop

// The Jam UI (10.7) without an engine: the lobby, a deep-linked join, the reaction cap.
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
}
