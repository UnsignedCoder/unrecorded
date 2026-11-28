pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// The background switch of Now Playing and full-screen lyrics (UI polish 2026-11-28, ADR-0189):
// two icon buttons, visualizer and cover art, writing the same setting as Settings > Visualizer >
// Full-screen background (`visualizer.fullscreen_background`), so both stay in sync.
//
// It never sits dead: with the visualizer off in Settings or in high contrast, the first button
// is the album colours (what is shown instead) and its tooltip says why; with the fallback player
// it still offers the visualizer and explains that it shows its idle motion.
Item {
    id: root
    /** Draws its own pill behind the buttons (Now Playing); off inside a bar that has a surface. */
    property bool framed: true
    /** Button size. */
    property real buttonSize: 36

    /** The setting's value: "visualizer" or "cover". */
    readonly property string choice: AppSettings.revision >= 0 && AppSettings.value("visualizer.fullscreen_background") === "cover" ? "cover" : "visualizer"
    /** The visualizer can be shown (on in Settings, not high contrast). */
    readonly property bool visualizerAvailable: AppSettings.revision >= 0 && AppSettings.value("visualizer.enabled") === true && !A11y.highContrast
    /** The fallback player gives the visualizer no sound: it shows its idle motion. */
    readonly property bool visualizerIdleOnly: PlayerBridge.source === "fallback"
    /** The first button's tooltip and accessible name. */
    readonly property string firstTip: {
        if (A11y.highContrast)
            return qsTr("Album colours behind (no visualizer in high contrast)")
        if (!visualizerAvailable)
            return qsTr("Album colours behind (the visualizer is off in Settings)")
        if (visualizerIdleOnly)
            return qsTr("Visualizer behind (idle motion: YouTube's own player gives it no sound to follow)")
        return qsTr("Visualizer behind")
    }
    /** The first button (tests). */
    readonly property alias visualizerButton: firstButton
    /** The second button (tests). */
    readonly property alias coverButton: coverButton

    /** Saves the choice (Settings reads the same key). */
    function choose(value) {
        if (value === choice)
            return
        const problem = AppSettings.setValue("visualizer.fullscreen_background", value)
        if (problem !== "")
            EngineBridge.showToast(problem)
    }

    implicitWidth: row.implicitWidth + (framed ? 4 : 0)
    implicitHeight: buttonSize + (framed ? 4 : 0)
    Accessible.role: Accessible.Grouping
    Accessible.name: qsTr("Background")

    Rectangle {
        anchors.fill: parent
        visible: root.framed
        radius: height / 2
        color: Theme.acrylic
        border.width: 1
        border.color: Theme.hairline
    }
    Row {
        id: row
        anchors.centerIn: parent
        spacing: 0
        IconButton {
            id: firstButton
            width: root.buttonSize
            height: root.buttonSize
            iconSize: 20
            iconName: root.visualizerAvailable ? "visualizer" : "palette"
            active: root.choice === "visualizer"
            toolTip: root.firstTip
            Accessible.checkable: true
            Accessible.checked: active
            onClicked: root.choose("visualizer")
        }
        IconButton {
            id: coverButton
            width: root.buttonSize
            height: root.buttonSize
            iconSize: 20
            iconName: "image"
            active: root.choice === "cover"
            toolTip: qsTr("Cover art behind")
            Accessible.checkable: true
            Accessible.checked: active
            onClicked: root.choose("cover")
        }
    }
}
