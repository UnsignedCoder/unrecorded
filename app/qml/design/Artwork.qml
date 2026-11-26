import QtQuick
import QtQuick.Effects
import YtmDesktop

// Artwork through the cached image provider, with a skeleton until it loads and a neutral
// tile if there's none. Rounded corners (or a circle for artists) via a mask.
Item {
    id: root
    property string url
    property int sizePx: 226
    property bool round: false
    property real radius: round ? width / 2 : Theme.radius.m

    Rectangle {
        anchors.fill: parent
        radius: root.radius
        color: Theme.surfaceRaised
    }
    Image {
        id: image
        anchors.fill: parent
        source: root.url !== "" ? EngineBridge.artUrl(root.url, root.sizePx) : ""
        sourceSize.width: root.sizePx
        sourceSize.height: root.sizePx
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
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
        source: image
        maskEnabled: true
        maskSource: mask
        visible: image.status === Image.Ready
    }
    Skeleton {
        anchors.fill: parent
        visible: image.status === Image.Loading
        radius: root.radius
    }
    Icon {
        anchors.centerIn: parent
        visible: root.url === "" || image.status === Image.Error
        name: "library"
        size: parent.width * 0.3
        color: Theme.textDisabled
    }
}
