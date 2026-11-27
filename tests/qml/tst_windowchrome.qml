import QtQuick
import QtQuick.Window
import QtTest
import YtmDesktop

// WindowChrome hit testing (6.5.1): what Windows is told about each point of the window.
TestCase {
    id: tc
    name: "WindowChrome"
    width: 1000
    height: 700
    visible: true
    when: windowShown

    readonly property int client: 0
    readonly property int caption: 1
    readonly property int hitMaxButton: 2

    Item {
        id: titleBar
        width: tc.width
        height: 56
        Rectangle { id: backButton; x: 8; y: 8; width: 40; height: 40 }
        Rectangle { id: search; x: 300; y: 8; width: 400; height: 40 }
        Rectangle { id: maxButton; x: tc.width - 92; width: 46; height: 56 }
        Rectangle { id: closeButton; x: tc.width - 46; width: 46; height: 56 }
    }
    WindowChrome {
        id: chrome
        titleBar: titleBar
        maximizeButton: maxButton
        interactiveItems: [backButton, search, closeButton]
    }

    function initTestCase() {
        chrome.window = tc.Window.window
    }

    function test_regions() {
        const w = tc.Window.window.width
        const h = tc.Window.window.height
        compare(chrome.hitTestAt(200, 28, false), caption)            // empty title bar drags
        compare(chrome.hitTestAt(20, 28, false), client)              // back button
        compare(chrome.hitTestAt(500, 28, false), client)             // search box
        compare(chrome.hitTestAt(tc.width - 70, 28, false), hitMaxButton) // Snap Layouts
        compare(chrome.hitTestAt(tc.width - 20, 28, false), client)   // close button
        compare(chrome.hitTestAt(500, 300, false), client)            // page content
        compare(chrome.hitTestAt(2, 300, false), 3)                   // Left
        compare(chrome.hitTestAt(w - 2, 300, false), 4)               // Right
        compare(chrome.hitTestAt(500, h - 2, false), 6)               // Bottom
        compare(chrome.hitTestAt(2, 2, false), 7)                     // TopLeft
    }

    // Full-screen lyrics (ADR-0177): no resize borders and no caption to drag in full screen.
    function test_fullScreenIsAllClient() {
        const w = tc.Window.window
        const before = w.visibility
        w.showFullScreen()
        tryVerify(() => w.visibility === Window.FullScreen, 3000)
        compare(chrome.hitTestAt(2, 300, false), client)
        compare(chrome.hitTestAt(200, 28, false), client)
        compare(chrome.hitTestAt(tc.width - 70, 28, false), client)
        if (before === Window.Maximized) w.showMaximized(); else w.showNormal()
        tryVerify(() => w.visibility !== Window.FullScreen, 3000)
        compare(chrome.hitTestAt(200, 28, false), caption)
    }

    function test_noResizeBordersWhenMaximised() {
        compare(chrome.hitTestAt(2, 300, true), client)
        compare(chrome.hitTestAt(200, 2, true), caption)
    }
}
