import QtQuick
import QtQuick.Dialogs
import YtmDesktop

// Liner Notes (plan 13.8): a year-in-review story from local stats, one animated card at a time,
// with Save PNG / Copy / Share through the Phase 8 ShareCardRenderer. The AI paragraph is
// optional ("Add a few words from the assistant"): it uses the assistant's consent and caps.
Item {
    id: page
    required property var router
    signal toast(string text)

    LinerNotesModel {
        id: notes
        Component.onCompleted: load(0)
    }
    ShareCardRenderer {
        id: renderer
        onFinished: (action, ok, message) => { if (message !== "") page.toast(message) }
    }
    FileDialog {
        id: saveDialog
        title: qsTr("Save the Liner Notes card")
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("PNG image (*.png)")]
        defaultSuffix: "png"
        onAccepted: if (cards.currentCard) renderer.save(cards.currentCard, selectedFile, 1)
    }

    Column {
        id: top
        x: Theme.spacing.xl
        y: Theme.spacing.l
        width: parent.width - Theme.spacing.xl * 2
        spacing: Theme.spacing.s
        Item {
            width: parent.width
            height: 40
            Label { anchors.verticalCenter: parent.verticalCenter; role: "display"; text: qsTr("Liner Notes") }
            Row {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: Theme.spacing.s
                IconButton {
                    objectName: "linerNotesPrevYear"
                    iconName: "chevron-left"
                    toolTip: qsTr("Previous year")
                    onClicked: notes.load(notes.year - 1)
                }
                Label { anchors.verticalCenter: parent.verticalCenter; role: "title"; text: notes.year > 0 ? String(notes.year) : "" }
                IconButton {
                    objectName: "linerNotesNextYear"
                    iconName: "chevron-right"
                    toolTip: qsTr("Next year")
                    enabled: notes.year < new Date().getFullYear()
                    onClicked: notes.load(notes.year + 1)
                }
            }
        }
        Label {
            secondary: true
            role: "caption"
            width: parent.width
            wrapMode: Text.Wrap
            text: qsTr("Made on this computer from what you played in Unrecorded. Imported YouTube Music history isn't counted.")
        }
    }

    ListView {
        id: cards
        objectName: "linerNotesCards"
        anchors.top: top.bottom
        anchors.topMargin: Theme.spacing.l
        anchors.bottom: actions.top
        anchors.bottomMargin: Theme.spacing.l
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(parent.width - Theme.spacing.xl * 2, 360 * 3 + Theme.spacing.l * 2)
        visible: !notes.empty && !notes.loading
        orientation: ListView.Horizontal
        snapMode: ListView.SnapOneItem
        highlightRangeMode: ListView.StrictlyEnforceRange
        preferredHighlightBegin: (width - 360) / 2
        preferredHighlightEnd: (width + 360) / 2
        spacing: Theme.spacing.l
        clip: true
        model: notes.cards
        keyNavigationEnabled: true
        focus: true
        Accessible.name: qsTr("Liner Notes cards")
        delegate: Item {
            id: slot
            required property var modelData
            required property int index
            width: 360
            height: cards.height
            readonly property bool current: ListView.isCurrentItem
            LinerNotesCard {
                id: storyCard
                anchors.centerIn: parent
                scale: Math.min(1, slot.height / 640) * (slot.current ? 1 : 0.92)
                Behavior on scale { enabled: !A11y.reducedMotion; NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
                card: slot.modelData
                index: slot.index
                year: String(notes.year)
                shown: slot.current
            }
            // The renderer grabs the card itself (unscaled, 3× export).
            property alias cardItem: storyCard
        }
        // What the renderer grabs: the current delegate's card.
        readonly property Item currentCard: currentItem ? currentItem.cardItem : null
    }

    EmptyState {
        anchors.centerIn: parent
        visible: (notes.empty || notes.error !== "") && !notes.loading
        iconName: "liner-notes"
        title: notes.error !== "" ? qsTr("Liner Notes aren't available") : qsTr("Nothing played in %1").arg(notes.year)
        body: notes.error !== "" ? notes.error : qsTr("Play some music and your story for the year builds up here.")
    }
    Spinner { anchors.centerIn: parent; visible: notes.loading; running: visible }

    Row {
        id: actions
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Theme.spacing.xl
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: Theme.spacing.s
        visible: !notes.empty && !notes.loading
        Button {
            objectName: "linerNotesSave"
            variant: "tonal"
            iconName: "download"
            text: qsTr("Save image")
            enabled: !renderer.busy && cards.currentCard !== null
            onClicked: {
                saveDialog.selectedFile = renderer.suggestedSaveUrl(qsTr("Liner Notes %1").arg(notes.year))
                saveDialog.open()
            }
        }
        Button {
            variant: "tonal"
            iconName: "copy"
            text: qsTr("Copy image")
            enabled: !renderer.busy && cards.currentCard !== null
            onClicked: renderer.copy(cards.currentCard, notes.shareTitle(cards.currentIndex), qsTr("Liner Notes %1").arg(notes.year))
        }
        Button {
            variant: "tonal"
            iconName: "share"
            text: qsTr("Share…")
            enabled: !renderer.busy && cards.currentCard !== null
            onClicked: renderer.share(cards.currentCard, notes.shareTitle(cards.currentIndex), qsTr("Liner Notes %1").arg(notes.year))
        }
        Button {
            objectName: "linerNotesNarrate"
            variant: "text"
            iconName: "assistant"
            visible: Assistant.available && Assistant.enabled
            enabled: !notes.narrating
            text: notes.narrating ? qsTr("Writing…") : qsTr("Add a few words from the assistant")
            Accessible.name: text
            onClicked: notes.narrate()
        }
    }
}
