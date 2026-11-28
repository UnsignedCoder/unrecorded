import QtQuick
import QtQuick.Effects
import YtmDesktop

// The "cover art" full-screen background (UI polish 2026-11-27, ADR-0161): the current track's
// artwork filling the surface, heavily blurred and under the same dark acrylic tint as the
// visualizer. Static: the blur is redone only when the artwork changes, nothing runs per frame.
//
// FullScreenBackground cross-fades it with the visualizer (ADR-0189): it waits for `ready`
// before fading the layer in, and draws the one shared tint itself (`tinted: false` here).
Item {
    id: root
    /** Artwork URL (PlayerBridge.track.thumbnail). */
    property string url
    /** The decoded image (the thumbnail provider for `url`); a host may hand a ready image URL instead. */
    property string imageSource: url !== "" ? EngineBridge.artUrl(url, 120) : ""
    /** Draw the acrylic tint on top (off when the host draws one tint over several layers). */
    property bool tinted: true
    /** The artwork is decoded (or there is none, or it failed): the layer can be faded in. */
    readonly property bool ready: imageSource === "" || art.status === Image.Ready || art.status === Image.Error
    /**
     * The first artwork appears at once (the host fades the whole layer); later ones, after a
     * track change, fade in over the base.
     */
    property bool settled: false
    onReadyChanged: if (ready) settleTimer.restart()
    Component.onCompleted: if (ready) settleTimer.restart()
    // A zero-interval Timer, not Qt.callLater (QT_UI.md 6.4): the first frame is drawn first.
    Timer { id: settleTimer; interval: 0; onTriggered: root.settled = true }

    Rectangle {
        anchors.fill: parent
        color: Theme.background
    }
    Image {
        id: art
        anchors.fill: parent
        // A small decode is enough under a heavy blur, and cheap to blur.
        source: root.imageSource
        sourceSize.width: 120
        sourceSize.height: 120
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        visible: false
    }
    MultiEffect {
        objectName: "coverBlur"
        anchors.fill: parent
        source: art
        visible: art.status === Image.Ready
        opacity: visible ? 1 : 0
        Behavior on opacity {
            enabled: root.settled
            NumberAnimation { duration: Theme.motion.slow }
        }
        // A backdrop blur, drawn once per artwork: the design pass's material tokens (ADR-0151).
        blurEnabled: Theme.material.blur > 0
        blurMax: Math.round(Number(Theme.material.blur))
        blur: 1.0
        saturation: Number(Theme.material.saturation)
    }
    Rectangle {
        anchors.fill: parent
        visible: root.tinted
        color: Theme.visualizerAcrylic
    }
}
