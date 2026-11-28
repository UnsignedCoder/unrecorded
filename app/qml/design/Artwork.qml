import QtQuick
import QtQuick.Effects
import YtmDesktop

// Artwork through the cached image provider, with a skeleton until it loads and a neutral
// tile if there's none. Rounded corners (or a circle for artists) via a mask.
//
// ADR-0188: artwork decoded earlier this session comes from memory, synchronously
// (`image://thumbmem/`), so a page built again shows it on its first frame; a miss falls back
// to the asynchronous provider. When the URL of the *same* item changes (a refresh brought new
// artwork; `identity` unchanged), the old image stays until the new one is ready, so nothing
// flashes to a skeleton.
Item {
    id: root
    property string url
    property int sizePx: 226
    property bool round: false
    property real radius: round ? width / 2 : Theme.radius.m
    /**
     * What the artwork belongs to (a card's or row's key). A URL change with the same identity
     * keeps the old image until the new one is in; a new identity (a reused delegate) drops it.
     * Empty: never keep.
     */
    property string identity: ""
    property string loadedIdentity: ""

    function reload() {
        const next = root.url !== "" ? EngineBridge.artSource(root.url, root.sizePx) : ""
        if (next === image.source.toString())
            return
        const keep = next !== "" && root.identity !== "" && root.identity === root.loadedIdentity && image.status === Image.Ready
        held.source = keep ? image.source : ""
        root.loadedIdentity = root.identity
        image.asynchronous = !next.startsWith("image://thumbmem/") // a memory hit loads in this frame
        image.source = next
    }
    onUrlChanged: reload()
    onSizePxChanged: reload()
    onIdentityChanged: if (identity !== loadedIdentity) held.source = "" // another item now: never show the last one's art
    Component.onCompleted: reload()

    Rectangle {
        anchors.fill: parent
        radius: root.radius
        color: Theme.surfaceRaised
    }
    Image {
        id: image
        anchors.fill: parent
        sourceSize.width: root.sizePx
        sourceSize.height: root.sizePx
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        visible: false
        onStatusChanged: {
            if (status === Image.Error && source.toString().startsWith("image://thumbmem/")) {
                // Dropped from memory since the check: load it the usual way.
                asynchronous = true
                source = EngineBridge.artUrl(root.url, root.sizePx)
            } else if (status === Image.Ready || status === Image.Error) {
                held.source = ""
            }
        }
    }
    // The previous artwork of the same item while the new one loads.
    Image {
        id: held
        anchors.fill: parent
        sourceSize.width: root.sizePx
        sourceSize.height: root.sizePx
        fillMode: Image.PreserveAspectCrop
        asynchronous: false // still referenced by `image` when it is set: Qt's pixmap cache has it
        visible: false
    }
    Rectangle {
        id: mask
        anchors.fill: parent
        radius: root.radius
        visible: false
        layer.enabled: true
    }
    MultiEffect {
        anchors.fill: parent
        source: image.status === Image.Ready ? image : held
        maskEnabled: true
        maskSource: mask
        visible: image.status === Image.Ready || held.status === Image.Ready
    }
    Skeleton {
        anchors.fill: parent
        visible: image.status === Image.Loading && held.status !== Image.Ready
        radius: root.radius
    }
    Icon {
        anchors.centerIn: parent
        visible: root.url === "" || (image.status === Image.Error && held.status !== Image.Ready)
        name: "library"
        size: parent.width * 0.3
        color: Theme.textDisabled
    }
}
