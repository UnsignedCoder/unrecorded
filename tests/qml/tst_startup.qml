import QtQuick
import QtTest
import YtmDesktop

// Animated startup (9.11.3): finishes on its own within its duration, any key skips it, it never
// takes focus or mouse input, and it reports how it rendered.
Item {
    id: root
    width: 800
    height: 600

    // What sits under the splash: clicks must reach it while the splash is up.
    Rectangle {
        id: under
        anchors.fill: parent
        property int clicks: 0
        MouseArea { anchors.fill: parent; onClicked: under.clicks += 1 }
    }

    Component { id: splashComponent; StartupSplash { anchors.fill: parent } }

    TestCase {
        id: testCase
        name: "StartupSplash"
        when: windowShown

        function test_finishesWithinItsDuration() {
            const splash = createTemporaryObject(splashComponent, root)
            verify(splash.visible)
            verify(Startup.watching, "watches for a skip while it plays")
            verify(splash.duration <= 1200, "never longer than 1.2 s")
            tryCompare(splash, "done", true, splash.duration + 1500)
            verify(!splash.visible)
            verify(!Startup.watching, "the input filter is removed when it ends")
        }

        function test_anyKeySkipsIt() {
            const splash = createTemporaryObject(splashComponent, root)
            wait(50)
            verify(!splash.done)
            keyClick(Qt.Key_A)
            tryCompare(splash, "done", true, 500)
        }

        function test_clicksGoThroughToTheWindow() {
            under.clicks = 0
            const splash = createTemporaryObject(splashComponent, root)
            wait(50)
            verify(!splash.done)
            mouseClick(root, 100, 100)
            compare(under.clicks, 1, "the click reached the item under the splash")
            tryCompare(splash, "done", true, 500)
        }

        // ADR-0210: the shell is built under the animation; the fade waits for its first page.
        function test_holdsBeforeTheFadeUntilTheContentIsReady() {
            const splash = createTemporaryObject(splashComponent, root, { contentReady: false })
            wait(splash.duration + 400)
            verify(!splash.done, "still up while the content is being built")
            compare(splash.opacity, 1, "held where the fade begins, fully opaque")
            verify(splash.t <= splash.fadeFrom + 0.001)
            splash.contentReady = true
            tryCompare(splash, "done", true, splash.duration + 1500)
        }

        function test_neverHoldsLongerThanItsCap() {
            const splash = createTemporaryObject(splashComponent, root, { contentReady: false, maxHoldMs: 300 })
            tryCompare(splash, "done", true, splash.duration + 2500)
        }

        function test_shortenedOnWarmStarts() {
            const splash = createTemporaryObject(splashComponent, root)
            compare(splash.duration, Startup.warmStart ? 600 : 1200)
            splash.skip()
            verify(splash.done)
        }
    }
}
