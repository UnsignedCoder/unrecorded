import QtQuick
import YtmDesktop

// One Liner Notes story card (plan 13.8): 360 × 640 card units, exported at 3× by
// ShareCardRenderer (1080 × 1920). Everything is plain text (Text.PlainText: names and titles
// are third-party data; the narrative comes from a model). `card` is one entry of
// LinerNotesModel.cards. `shown` drives the entrance animation; it is skipped when Windows asks
// for reduced motion, and the export grabs the final state either way.
Rectangle {
    id: card
    property var card: ({})
    property int index: 0
    property bool shown: true
    property string year: ""

    width: 360
    height: 640
    radius: Theme.radius.l
    clip: true
    // Each kind gets its own blend of the theme's colours (no literals: skins recolour it).
    gradient: Gradient {
        GradientStop { position: 0.0; color: Qt.tint(Theme.surfaceRaised, Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.18 + 0.06 * (card.index % 4))) }
        GradientStop { position: 1.0; color: Theme.background }
    }
    Accessible.role: Accessible.StaticText
    Accessible.name: [card.card.eyebrow, card.card.headline, card.card.body].concat(card.card.items || []).join(". ")

    // A slowly turning groove ring: the record motif of the brand mark, behind the text.
    Item {
        id: groove
        width: 520
        height: 520
        x: card.width - 300
        y: -180
        opacity: 0.16
        Repeater {
            model: 4
            Rectangle {
                required property int index
                anchors.centerIn: parent
                width: groove.width - index * 70
                height: width
                radius: width / 2
                color: "transparent"
                border.width: 2
                border.color: Theme.accent
            }
        }
        RotationAnimation on rotation {
            running: card.shown && !A11y.reducedMotion && Theme.motion.slow > 0 // animations off (the phone's too): still
            from: 0
            to: 360
            duration: Theme.motion.slow * 60
            loops: Animation.Infinite
        }
    }

    Column {
        id: content
        x: 28
        width: card.width - 56
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.spacing.m
        opacity: card.shown ? 1 : 0
        transform: Translate { y: card.shown ? 0 : 40; Behavior on y { enabled: !A11y.reducedMotion; NumberAnimation { duration: Theme.motion.slow; easing.type: Easing.OutCubic } } }
        Behavior on opacity { enabled: !A11y.reducedMotion; NumberAnimation { duration: Theme.motion.slow } }

        Label {
            width: parent.width
            role: "caption"
            color: Theme.accent
            font.weight: Font.Bold
            font.capitalization: Font.AllUppercase
            text: card.card.eyebrow || ""
        }
        Text {
            textFormat: Text.PlainText
            width: parent.width
            visible: text !== ""
            text: card.card.headline || ""
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: card.card.kind === "minutes" || card.card.kind === "intro" ? 40 : 34
            font.weight: Font.Black
            wrapMode: Text.Wrap
            maximumLineCount: 4
            elide: Text.ElideRight
            lineHeight: 1.05
        }
        Text {
            textFormat: Text.PlainText
            width: parent.width
            visible: text !== ""
            text: card.card.body || ""
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: card.card.kind === "narrative" ? 19 : 17
            wrapMode: Text.Wrap
            maximumLineCount: card.card.kind === "narrative" ? 14 : 5
            elide: Text.ElideRight
            lineHeight: 1.2
        }
        Column {
            width: parent.width
            spacing: Theme.spacing.s
            Repeater {
                model: card.card.items || []
                Text {
                    required property string modelData
                    required property int index
                    textFormat: Text.PlainText
                    width: parent.width
                    text: modelData
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: 16
                    elide: Text.ElideRight
                    opacity: card.shown ? 1 : 0
                    Behavior on opacity { enabled: !A11y.reducedMotion; SequentialAnimation { PauseAnimation { duration: Theme.motion.fast * 0.66 * index } NumberAnimation { duration: Theme.motion.normal } } }
                }
            }
        }
    }

    Label {
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: 28
        role: "caption"
        secondary: true
        text: qsTr("Liner Notes %1 · Unrecorded").arg(card.year)
    }
}
