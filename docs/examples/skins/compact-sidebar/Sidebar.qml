import QtQuick
import YtmDesktop

// Example skin: an icon-only sidebar. Uses only the public skin API (Theme, IconButton,
// `router`). The network probe shows that skins can't reach the internet.
Rectangle {
    id: side
    property var router            // set by the shell after loading
    property string netStatus: "probing network…"
    implicitWidth: 72
    color: Theme.surface

    Column {
        anchors.horizontalCenter: parent.horizontalCenter
        y: Theme.spacing.m
        spacing: Theme.spacing.s
        IconButton { iconName: "home"; toolTip: "Home"; active: !!side.router && side.router.current.page === "home"; onClicked: side.router.go("home", {}) }
        IconButton { iconName: "explore"; toolTip: "Explore"; active: !!side.router && side.router.current.page === "explore"; onClicked: side.router.go("explore", {}) }
        IconButton { iconName: "library"; toolTip: "Library"; active: !!side.router && side.router.current.page === "library"; onClicked: side.router.go("library", {}) }
        IconButton { iconName: "settings"; toolTip: "Appearance"; active: !!side.router && side.router.current.page === "themes"; onClicked: side.router.go("themes", {}) }
    }
    Text {
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Theme.spacing.m
        width: parent.width
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        font.pixelSize: 10
        color: Theme.textSecondary
        text: side.netStatus
    }
    Component.onCompleted: {
        const xhr = new XMLHttpRequest()
        xhr.onreadystatechange = function() {
            if (xhr.readyState === XMLHttpRequest.DONE)
                side.netStatus = xhr.status === 200 ? "NETWORK OPEN" : "network blocked"
        }
        xhr.open("GET", "https://example.com/")
        xhr.send()
    }
}
