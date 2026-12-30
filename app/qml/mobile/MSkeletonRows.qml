import QtQuick
import YtmDesktop

// Placeholder rows while a list loads for the first time (14.6.3; MOBILE_UX.md: skeletons, not
// spinners). `count` rows shaped like the real ones (artwork, two text bars), shimmering at
// Theme.motion.shimmer (still when animations are off). Never shown over cached content.
Column {
    id: root
    property int count: 6
    /** "song" (48 dp artwork), "twoLine" (56 dp) or "avatar" (round 56 dp). */
    property string size: "song"
    property real sideMargin: 16

    Accessible.role: Accessible.StaticText
    Accessible.name: qsTr("Loading")

    Repeater {
        model: root.count
        delegate: Item {
            required property int index
            width: root.width
            height: root.size === "song" ? MTokens.rowSong : MTokens.rowTwoLine
            readonly property real art: root.size === "song" ? MTokens.miniArtwork : 56
            Skeleton {
                id: art
                x: root.sideMargin
                anchors.verticalCenter: parent.verticalCenter
                width: parent.art
                height: parent.art
                radius: root.size === "avatar" ? width / 2 : MTokens.radius.xs
            }
            Column {
                anchors.left: art.right
                anchors.leftMargin: MTokens.space.l
                anchors.verticalCenter: parent.verticalCenter
                spacing: MTokens.space.s
                // Varied widths, so the block reads as text rather than a grid.
                Skeleton { width: [180, 140, 210, 160, 120, 190][index % 6]; height: 14; radius: 7 }
                Skeleton { width: [110, 90, 130, 80, 120, 100][index % 6]; height: 12; radius: 6 }
            }
        }
    }
}
