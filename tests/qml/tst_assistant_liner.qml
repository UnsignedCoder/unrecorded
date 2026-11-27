import QtQuick
import QtTest
import YtmDesktop

// 13.7 / 13.8 pages without an engine: they load, nothing can be sent while the assistant isn't
// set up, Liner Notes shows its empty/unavailable state, and story cards keep plain text.
TestCase {
    id: tc
    name: "AssistantAndLinerNotes"
    width: 1100
    height: 760
    visible: true
    when: windowShown

    Router { id: router }
    Component { id: assistantComp; AssistantPage { router: router; width: 1100; height: 760 } }
    Component { id: linerComp; LinerNotesPage { router: router; width: 1100; height: 760 } }
    Component { id: cardComp; LinerNotesCard {} }

    function findChild(item, name) {
        if (!item)
            return null
        if (item.objectName === name)
            return item
        const kids = item.children || []
        for (let i = 0; i < kids.length; ++i) {
            const hit = findChild(kids[i], name)
            if (hit)
                return hit
        }
        return null
    }

    function test_assistantPageCantSendUntilSetUp() {
        const page = createTemporaryObject(assistantComp, tc)
        verify(page)
        compare(page.ready, false)
        const input = findChild(page, "assistantInput")
        const send = findChild(page, "assistantSend")
        verify(input && send)
        compare(input.enabled, false)
        compare(send.enabled, false)
    }

    function test_linerNotesWithoutAnEngineShowsItsState() {
        const page = createTemporaryObject(linerComp, tc)
        verify(page)
        const cards = findChild(page, "linerNotesCards")
        verify(cards)
        compare(cards.visible, false)
    }

    function test_cardTextIsPlain() {
        const card = createTemporaryObject(cardComp, tc, { card: { kind: "top_artist", eyebrow: "Top artist", headline: "<img src=http://x/y.png>Name", body: "<b>b</b>", items: [] }, year: "2026" })
        verify(card)
        compare(card.width, 360)
        compare(card.height, 640)
        // The headline shows the markup as characters, so nothing was fetched or styled.
        let plain = 0
        function walk(item) {
            if (item.textFormat !== undefined && item.text !== undefined && String(item.text).indexOf("<img") >= 0) {
                compare(item.textFormat, Text.PlainText)
                ++plain
            }
            const kids = item.children || []
            for (let i = 0; i < kids.length; ++i)
                walk(kids[i])
        }
        walk(card)
        compare(plain, 1)
    }
}
