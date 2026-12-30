import QtQuick

// Made-up listening history and Liner Notes for the preview and the QML tests (14.6.6): stand-ins
// with the shape of HistoryModel and LinerNotesModel (no engine, no account, no network), passed
// to MHistoryPage and MLinerNotesPage as `route.props.fixture`. Our own invented names.
Item {
    id: root
    /** A HistoryModel stand-in: rows, loading, error, import state and the calls the page makes. */
    readonly property alias history: historyModel
    /** A LinerNotesModel stand-in. */
    readonly property alias liner: linerModel
    /** The Liner Notes cards the history page's stats strip reads. */
    readonly property var stats: linerModel.cards
    /** Calls the page made (tests read them). */
    property var played: []
    property var removed: []

    readonly property var rows: [
        { instanceId: "p1", title: "Paper Lanterns", artistsText: "Ivy Marlowe", timeLabel: "21:42", dayLabel: "Today", playable: true },
        { instanceId: "p2", title: "Northbound Static", artistsText: "The Lowlights", timeLabel: "21:38", dayLabel: "Today", playable: true },
        { instanceId: "p3", title: "Glasshouse", artistsText: "Ottilie & the Fog", timeLabel: "08:15", dayLabel: "Today", playable: false },
        { instanceId: "p4", title: "A Slow Year (Live at the Old Mill)", artistsText: "Benedikt Saar, Juno Reyes", timeLabel: "23:02", dayLabel: "Yesterday", playable: true },
        { instanceId: "p5", title: "Night Swim", artistsText: "Juno Reyes", timeLabel: "22:47", dayLabel: "Yesterday", playable: true },
        { instanceId: "p6", title: "Copper Sun", artistsText: "The Lowlights", timeLabel: "18:10", dayLabel: "Monday", playable: true },
        { instanceId: "p7", title: "Static Bloom", artistsText: "Ottilie & the Fog", timeLabel: "17:55", dayLabel: "Monday", playable: true },
        { instanceId: "p8", title: "Harbour Lights", artistsText: "Ivy Marlowe", timeLabel: "09:30", dayLabel: "Monday", playable: true }
    ]

    ListModel {
        id: historyModel
        property bool loading: false
        property string error: ""
        property string importState: "unavailable"
        property int importedCount: 0
        function fill() {
            clear()
            for (const r of root.rows)
                append(r)
        }
        function reload() {
            error = ""
            fill()
        }
        function clearAll() { clear() }
        function playAt(i) { root.played = root.played.concat([get(i).instanceId]) }
        // ListModel's own remove(index) deletes the row; record it for the tests.
        onRowsRemoved: (parent, first, last) => { root.removed = root.removed.concat([first]) }
        Component.onCompleted: fill()
    }

    QtObject {
        id: linerModel
        property int year: 2026
        property bool loading: false
        property string error: ""
        readonly property bool empty: cards.length === 0
        property var cards: [
            { kind: "intro", eyebrow: "Liner Notes", headline: "Your 2026 in music", body: "Made from what you played in Unrecorded.", items: [] },
            { kind: "minutes", eyebrow: "Time listened", headline: "18,240 minutes", body: "That's 12 days of music.", items: [] },
            { kind: "top_artist", eyebrow: "Top artist", headline: "Ivy Marlowe", body: "1,320 minutes together.", items: [] },
            { kind: "top_tracks", eyebrow: "On repeat", headline: "Your top songs", body: "", items: ["Paper Lanterns", "Night Swim", "Glasshouse", "Copper Sun", "Static Bloom"] },
            { kind: "streak", eyebrow: "Longest streak", headline: "41 days in a row", body: "From 3 March to 12 April.", items: [] },
            { kind: "narrative", eyebrow: "In a few words", headline: "", body: "An assistant paragraph: never shown on the phone.", items: [] },
            { kind: "outro", eyebrow: "See you next year", headline: "Thanks for listening", body: "", items: [] }
        ]
        function load(y) { year = y > 0 ? y : 2026 }
        function shareTitle(i) { return cards[i] ? cards[i].headline : "" }
    }
}
