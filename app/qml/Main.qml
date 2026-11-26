import QtQuick
import QtQuick.Window
import YtmDesktop

// Phase 6.2 bridge check: account/backend state, the home page through ShelfPageModel, and
// playback through PlayerBridge. Replaced by the real shell in 6.5 (docs/ui/QT_UI.md).
Window {
    id: root
    width: 1100
    height: 720
    visible: true
    color: "#0f0f0f"
    title: qsTr("YTM Desktop")

    ShelfPageModel {
        id: home
        browseId: "FEmusic_explore"
    }

    Column {
        anchors.fill: parent
        anchors.margins: 24
        spacing: 10

        Text {
            text: qsTr("Engine %1 (API v%2)").arg(EngineBridge.engineVersion).arg(EngineBridge.apiVersion)
            color: "#ffffff"
            font.pixelSize: 22
            font.weight: Font.Bold
        }
        Text {
            text: EngineBridge.signedIn ? qsTr("Signed in as %1%2").arg(EngineBridge.accountName).arg(EngineBridge.premium ? " (Premium)" : "")
                                        : qsTr("Signed out")
            color: "#8b949e"
            font.pixelSize: 14
        }
        Text {
            objectName: "backendLabel"
            text: qsTr("Backend: %1 (%2)%3").arg(EngineBridge.backend).arg(EngineBridge.backendReason).arg(EngineBridge.online ? "" : " [offline]")
            color: EngineBridge.showFallbackBanner ? "#f85149" : "#3fb950"
            font.pixelSize: 14
        }
        Text {
            text: home.loading ? qsTr("Loading homeâ€¦") : home.error !== "" ? qsTr("Home failed: %1").arg(home.error)
                                                       : qsTr("Home: %1 shelves").arg(home.count)
            color: "#c9d1d9"
            font.pixelSize: 14
        }
        Text {
            text: PlayerBridge.hasTrack ? qsTr("%1 - %2  [%3, %4]  %5 / %6 s")
                                          .arg(PlayerBridge.track.title).arg(PlayerBridge.track.artistsText)
                                          .arg(PlayerBridge.state).arg(PlayerBridge.source)
                                          .arg(Math.floor(PlayerBridge.position / 1000)).arg(Math.floor(PlayerBridge.duration / 1000))
                                        : qsTr("Nothing playing")
            color: "#c9d1d9"
            font.pixelSize: 14
        }

        ListView {
            width: parent.width
            height: parent.height - 160
            clip: true
            model: home
            spacing: 6
            delegate: Column {
                required property string title
                required property var cards
                required property var tracks
                width: ListView.view.width
                Text {
                    text: title
                    color: "#ffffff"
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                }
                Repeater {
                    model: Math.min(tracks.length, 3)
                    delegate: Rectangle {
                        required property int index
                        width: 520
                        height: 26
                        radius: 4
                        color: hover.hovered ? "#21262d" : "transparent"
                        HoverHandler { id: hover }
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            x: 8
                            text: "â–¶  " + tracks[index].title + " - " + tracks[index].artistsText
                            color: "#c9d1d9"
                            font.pixelSize: 13
                        }
                        TapHandler { onTapped: EngineBridge.playTracks(tracks, index, title) }
                    }
                }
                Row {
                    spacing: 10
                    Repeater {
                        model: cards.slice(0, 6)
                        delegate: Column {
                            required property var modelData
                            spacing: 4
                            Rectangle {
                                width: 120
                                height: 120
                                radius: 6
                                color: palette.ready ? palette.dark : "#1c1c1c"
                                clip: true
                                // Artwork through image://thumb (engine cache + host allowlist).
                                Image {
                                    anchors.fill: parent
                                    anchors.margins: 10
                                    source: EngineBridge.artUrl(modelData.thumbnail, 226)
                                    sourceSize: Qt.size(100, 100)
                                    fillMode: Image.PreserveAspectCrop
                                    asynchronous: true
                                }
                                PaletteExtractor {
                                    id: palette
                                    source: modelData.thumbnail
                                }
                                Rectangle {
                                    anchors.right: parent.right
                                    anchors.bottom: parent.bottom
                                    width: 18
                                    height: 18
                                    radius: 9
                                    color: palette.vibrant
                                    border.color: "white"
                                }
                            }
                            Text {
                                width: 120
                                elide: Text.ElideRight
                                text: modelData.title
                                color: "#8b949e"
                                font.pixelSize: 12
                            }
                        }
                    }
                }
            }
        }
    }
}
