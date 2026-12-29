import QtQuick
import QtTest
import YtmDesktop

// Unrecorded Connect's desktop UI (plan 10.10.5) without an engine: the devices button and panel,
// pairing (code + QR, check code), and the player bar showing another device that plays
// ("Playing on <device>", ADR-0205). The bridge's simulateForTest stands in for the engine.
// Screenshots go to ytmShotsDir (QuickTestMain.cpp: YTM_SHOTS_DIR, else the test process's temp folder).
Item {
    id: stage
    width: 1200
    height: 760

TestCase {
    id: tc
    name: "Connect"
    when: windowShown
    width: 1200
    height: 760

    Component { id: buttonComponent; ConnectButton { x: 900; y: 680; width: 40; height: 40 } }
    Component { id: barComponent; PlayerBar { y: 676; width: 1200 } }
    Component { id: fullScreenPlayerComponent; FullScreenPlayer { y: 600; width: 900 } }

    readonly property var desk: ({ id: "desk0000000000000000000", name: "Desk", type: "desktop", isSelf: true, state: "idle" })
    readonly property var laptop: ({ id: "lapt0000000000000000000", name: "Living room PC", type: "desktop", state: "playing", videoId: "dQw4w9WgXcQ",
                                     title: "Never Gonna Give You Up", artist: "Rick Astley", positionMs: 61000, durationMs: 213000, volume: 70 })
    readonly property var phone: ({ id: "phon0000000000000000000", name: "Pixel", type: "phone", canPlay: false, state: "idle" })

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
    function findByName(item, name) {
        if (item.objectName === name)
            return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByName(item.children[i], name)
            if (found)
                return found
        }
        return null
    }
    function shot(name) {
        const dir = typeof ytmShotsDir !== "undefined" ? ytmShotsDir : ""
        if (dir === "")
            return
        grabImage(stage.Window.contentItem).save(dir + "/" + name + ".png") // throws when it can't be written
    }

    function cleanup() {
        Connect.simulateForTest({})
    }

    function test_offWithoutAGroup() {
        verify(!Connect.hasGroup)
        compare(Connect.connection, "off")
        verify(!Connect.remoteActive)
        compare(Connect.validateCode("abcd-1234"), "")
        verify(Connect.validateCode("abcu1234") !== "", "U isn't in the code alphabet")
        const b = createTemporaryObject(buttonComponent, stage)
        verify(b)
        compare(b.button.objectName, "playerDevices")
        mouseClick(b.button)
        tryVerify(() => b.panel.opened)
        verify(findByText(b.panel.contentItem, qsTr("Add a device")) !== null)
        verify(b.panel.y < 0, "above the button")
        compare(Connect.connection, "off", "opening the panel sends nothing")
        b.panel.close()
    }

    function test_devicesListAndPlayThere() {
        Connect.simulateForTest({ devices: [desk, laptop, phone], active: laptop.id })
        verify(Connect.hasGroup)
        verify(Connect.remoteActive)
        compare(Connect.devices.length, 3)
        const b = createTemporaryObject(buttonComponent, stage)
        verify(b.button.active, "lit while another device plays")
        b.panel.open()
        tryVerify(() => b.panel.opened)
        verify(findByText(b.panel.contentItem, qsTr("Desk (this computer)")) !== null)
        verify(findByText(b.panel.contentItem, qsTr("Playing: %1 · %2").arg(laptop.title).arg(laptop.artist)) !== null)
        verify(findByText(b.panel.contentItem, qsTr("Remote control")) !== null, "the phone can't play")
        const here = findByName(b.panel.contentItem, "connectPlayOn_Desk")
        verify(here && here.visible)
        compare(here.text, qsTr("Play here"))
        verify(!findByName(b.panel.contentItem, "connectPlayOn_Pixel").visible)
        wait(250)
        shot("connect-devices-panel")
        b.panel.close()
    }

    function test_playerBarShowsTheDeviceThatPlays() {
        Connect.simulateForTest({ devices: [desk, laptop], active: laptop.id })
        const bar = createTemporaryObject(barComponent, stage)
        verify(bar)
        verify(bar.visible, "shown even with nothing local (the app just opened)")
        verify(bar.remote)
        const strip = findByName(bar, "playingOnBar")
        verify(strip && strip.visible)
        verify(findByText(bar, qsTr("Playing on %1").arg("Living room PC")) !== null)
        verify(findByText(bar, laptop.title) !== null, "the remote track, not a restored local one")
        verify(findByText(bar, laptop.artist) !== null)
        verify(Connect.remotePositionMs >= 61000)
        const play = findByName(bar, "transportPlay")
        compare(play.iconName, "pause", "it plays there")
        const before = Connect.remotePositionMs
        wait(700)
        verify(Connect.remotePositionMs > before, "the position runs live")
        shot("connect-playing-on-bar")
        // Nothing plays remotely any more: the bar goes back to the local player.
        Connect.simulateForTest({ devices: [desk], active: "" })
        verify(!bar.remote)
        verify(!strip.visible)
    }

    function test_pairingShowsCodeQrAndCheckCode() {
        Connect.simulateForTest({ devices: [desk], pairing: { stage: "code", code: "7K2M-QX9D", qr: "https://52.19.60.1/connect/#pair=7K2MQX9D" } })
        const b = createTemporaryObject(buttonComponent, stage)
        b.panel.open()
        tryVerify(() => b.panel.opened)
        const qr = findByName(b.panel.contentItem, "connectQr")
        verify(qr && qr.visible)
        verify(qr.rows.length >= 21, "a real QR symbol")
        compare(qr.rows.length, qr.rows[0].length)
        compare(findByName(b.panel.contentItem, "connectCode").text, "7K2M-QX9D")
        wait(250)
        shot("connect-pairing-code")
        Connect.simulateForTest({ devices: [desk], pairing: { stage: "confirm", inviter: true, sas: "042 917", peerName: "Pixel" } })
        tryVerify(() => findByName(b.panel.contentItem, "connectSas").visible)
        compare(findByName(b.panel.contentItem, "connectSas").text, "042 917")
        verify(findByText(b.panel.contentItem, qsTr("Let \"%1\" in?").arg("Pixel")) !== null)
        verify(findByName(b.panel.contentItem, "connectApprove").visible)
        wait(250)
        shot("connect-pairing-confirm")
        b.panel.close()
    }

    function test_fullScreenPlayerHasTheDevicesButton() {
        const player = createTemporaryObject(fullScreenPlayerComponent, stage)
        verify(player)
        verify(player.connectButton.visible)
        player.connectButton.panel.open()
        tryVerify(() => player.connectButton.panel.opened)
        verify(player.interacting, "the bar stays shown while the devices panel is open")
        player.connectButton.panel.close()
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

    function test_devicesPanelIsSolid() {
        createTemporaryObject(whitePage, stage)
        const b = createTemporaryObject(buttonComponent, stage)
        b.panel.open()
        verifyPanelIsSolid(b.panel)
        b.panel.close()
    }
}
}
