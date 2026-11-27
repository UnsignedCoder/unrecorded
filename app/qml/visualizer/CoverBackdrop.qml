import QtQuick
import QtQuick.Effects
import YtmDesktop

// The "cover art" full-screen background (UI polish 2026-11-27, ADR-0161): the current track's
// artwork filling the surface, heavily blurred and under the same dark acrylic tint as the
// visualizer. Static: the blur is redone only when the artwork changes, nothing runs per frame.
Item {
    id: root
    /** Artwork URL (PlayerBridge.track.thumbnail). */
    property string url

    Rectangle {
        anchors.fill: parent
        color: Theme.background
    }
    Image {
        id: art
        anchors.fill: parent
        // A small decode is enough under a heavy blur, and cheap to blur.
        source: root.url !== "" ? EngineBridge.artUrl(root.url, 120) : ""
        sourceSize.width: 120
        sourceSize.height: 120
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        visible: false
    }
    MultiEffect {
        anchors.fill: parent
        source: art
        visible: art.status === Image.Ready
        opacity: visible ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: Theme.motion.slow } }
        // A backdrop blur, drawn once per artwork: the design pass's material tokens (ADR-0151).
        blurEnabled: Theme.material.blur > 0
        blurMax: Math.round(Number(Theme.material.blur))
        blur: 1.0
        saturation: Number(Theme.material.saturation)
    }
    Rectangle {
        anchors.fill: parent
        color: Theme.visualizerAcrylic
    }
}
