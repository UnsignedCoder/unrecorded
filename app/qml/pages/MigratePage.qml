import QtQuick
import QtQuick.Dialogs
import YtmDesktop

// Migrate & sync (ADR-0191 to ADR-0195): bring a Spotify library to YouTube Music with no song
// limit, review the songs the matcher wasn't sure about, and optionally keep both in sync.
// `service` is the Migration singleton (tests pass a stand-in with the same shape). Every
// title and name here comes from Spotify, YouTube Music or a file the user picked: Label and
// Toggle render plain text only. Nothing changes on either account until the user presses a
// button that says what it will do.
Flickable {
    id: page
    property var router: null
    property var service: Migration

    readonly property var st: service.state || ({})
    readonly property var source: st.source || ({ origin: "none", playlists: [] })
    readonly property var counts: st.counts || ({})
    readonly property string phase: st.phase || "idle"
    readonly property bool hasSource: source.origin !== "none" && source.origin !== undefined
    readonly property bool jobActive: phase === "matching" || phase === "writing"
    readonly property bool hasJob: phase !== "idle"
    readonly property var review: service.reviewItems || []
    readonly property var pairs: st.pairs || []
    readonly property var setupPairs: st.setupPairs || []

    /** Playlists the user unticked (index -> true); everything readable is picked by default. */
    property var unpicked: ({})
    /** Manual-search answers by review key. */
    property var searchResults: ({})
    /** The source of truth chosen for setting up sync. */
    property string syncMode: page.hasJob && page.phase === "done" ? "merge" : "spotify"
    /** Playlist pairs added in the sync setup: [{spotifyId, ytmId, name}]. */
    property var playlistPairs: []
    property bool syncLiked: true
    property bool understoodRemovals: false
    /** The redirect URI was copied (the button says so). */
    property bool copied: false
    /** The guide is open again for a client id that was already saved. */
    property bool editingClientId: false
    readonly property bool hasClientId: AppSettings.revision >= 0 && page.service.isValidClientId(String(AppSettings.value("migration.spotify_client_id") || ""))

    clip: true
    contentHeight: column.implicitHeight + Theme.spacing.xxl * 2
    boundsBehavior: Flickable.StopAtBounds

    Connections {
        target: page.service
        ignoreUnknownSignals: true
        function onReviewSearchResults(key, candidates) {
            const copy = Object.assign({}, page.searchResults)
            copy[key] = candidates
            page.searchResults = copy
        }
    }

    function setting(key) { return AppSettings.revision >= 0 ? AppSettings.value(key) : undefined }
    function plural(n, one, many) { return (n === 1 ? one : many).arg(Number(n).toLocaleString(Qt.locale(), "f", 0)) }
    function pickedPlaylists() {
        const out = []
        const lists = page.source.playlists || []
        for (let i = 0; i < lists.length; ++i)
            if (lists[i].readable && !page.unpicked[i])
                out.push(i)
        return out
    }
    function selectedSongs() {
        let n = likedToggle.checked ? (page.source.liked || 0) : 0
        const lists = page.source.playlists || []
        if (playlistsToggle.checked)
            for (const i of page.pickedPlaylists())
                n += lists[i].tracks
        return n
    }
    // One paced search per song plus one write, about 3.25 s each (ADR-0194).
    function estimate(songs) {
        const seconds = songs * 2 * 3.25
        if (seconds < 3600)
            return qsTr("about %1 minutes").arg(Math.max(1, Math.round(seconds / 60)))
        return qsTr("about %1 hours").arg((seconds / 3600).toFixed(seconds < 36000 ? 1 : 0))
    }
    function phaseLabel(p) {
        switch (p) {
        case "matching": return qsTr("Finding your songs on YouTube Music")
        case "writing": return qsTr("Adding them to your library")
        case "review": return qsTr("A few songs need you")
        case "done": return qsTr("Migration finished")
        case "cancelled": return qsTr("Migration cancelled")
        case "failed": return qsTr("Migration stopped")
        }
        return ""
    }
    function progress() {
        const songs = page.counts.songs || 0
        if (page.phase === "matching")
            return songs > 0 ? (songs - (page.counts.pending || 0)) / songs : 0
        if (page.phase === "writing")
            return (page.counts.toWrite || 0) > 0 ? (page.counts.written || 0) / page.counts.toWrite : 0
        return page.hasJob ? 1 : 0
    }
    function opText(op) {
        switch (op) {
        case "add_ytm": return qsTr("Add on YouTube Music")
        case "remove_ytm": return qsTr("Remove from YouTube Music")
        case "add_spotify": return qsTr("Add on Spotify")
        case "remove_spotify": return qsTr("Remove from Spotify")
        }
        return op
    }
    function formatDuration(seconds) {
        const s = Math.max(0, Math.floor(seconds || 0))
        return s === 0 ? "" : Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0")
    }
    function totalRemovals(list) {
        let n = 0
        for (const p of list)
            n += p.pendingRemoves || 0
        return n
    }

    // A titled card.
    component Panel: Rectangle {
        default property alias content: body.data
        property alias spacing: body.spacing
        width: column.width
        height: body.implicitHeight + Theme.spacing.l * 2
        radius: Theme.radius.l
        color: Theme.surface
        Column {
            id: body
            x: Theme.spacing.l
            y: Theme.spacing.l
            width: parent.width - Theme.spacing.l * 2
            spacing: Theme.spacing.m
        }
    }
    // A thin progress bar.
    component Bar: Rectangle {
        property real value: 0
        width: parent ? parent.width : 200
        height: 6
        radius: 3
        color: Theme.surfaceRaised
        Rectangle {
            width: parent.width * Math.max(0, Math.min(1, parent.value))
            height: parent.height
            radius: parent.radius
            color: Theme.accent
            Behavior on width { NumberAnimation { duration: Theme.motion.fast } }
        }
    }

    FolderDialog {
        id: exportFolder
        title: qsTr("Choose the folder you extracted your Spotify data into")
        onAccepted: page.service.importExport([selectedFolder])
    }

    Column {
        id: column
        x: Theme.spacing.xl
        y: Theme.spacing.l
        width: Math.min(page.width - Theme.spacing.xl * 2, 780)
        spacing: Theme.spacing.l

        Label { role: "display"; text: qsTr("Migrate & sync") }
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            secondary: true
            text: qsTr("Bring your Spotify library to YouTube Music: liked songs, playlists, albums and artists. No song limit and nothing to pay. It runs in the background at a gentle pace, so big libraries take a while.")
        }
        Label {
            width: parent.width
            visible: (page.service.message || "") !== ""
            wrapMode: Text.Wrap
            color: Theme.danger
            text: page.service.message || ""
        }
        Label {
            width: parent.width
            visible: page.st.accountMismatch === true
            wrapMode: Text.Wrap
            color: Theme.danger
            text: qsTr("This migration or sync belongs to another YouTube Music account. Switch back to that account to continue.")
        }

        // --- 1. Where the songs come from ---
        Label { role: "headline"; text: qsTr("1. Your Spotify library") }
        Panel {
            id: connectCard
            objectName: "connectCard"
            Row {
                spacing: Theme.spacing.xs
                Label { role: "title"; text: qsTr("Connect Spotify") }
                InfoButton {
                    anchors.verticalCenter: parent.verticalCenter
                    topic: qsTr("Connect Spotify")
                    explanation: qsTr("Unrecorded never sees your Spotify password. You sign in on Spotify's own page in your browser, and the key Spotify hands back stays encrypted on this PC.")
                }
            }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                secondary: true
                text: qsTr("Reads and changes your library, so two-way sync can work too. Spotify asks every app to have its own free \"developer app\", so you make one for yourself once. It takes about five minutes.")
            }

            // Connected
            Column {
                width: parent.width
                spacing: Theme.spacing.s
                visible: page.st.spotifyConnected === true
                Label { width: parent.width; text: qsTr("Connected as %1").arg(page.st.spotifyName || "") }
                Row {
                    spacing: Theme.spacing.s
                    Button {
                        objectName: "readSpotifyButton"
                        text: page.st.loadingSource ? qsTr("Reading…") : qsTr("Read my library")
                        enabled: !page.st.loadingSource && !page.jobActive
                        onClicked: page.service.loadFromSpotify()
                    }
                    Button { variant: "text"; text: qsTr("Disconnect"); onClicked: page.service.disconnectSpotify() }
                }
            }

            // Step-by-step guide to the user's own Spotify app (shown until a client id is saved)
            Column {
                id: guide
                objectName: "clientIdGuide"
                width: parent.width
                spacing: Theme.spacing.m
                visible: page.st.spotifyConnected !== true && (!page.hasClientId || page.editingClientId)

                GuideStep {
                    width: guide.width
                    number: 1
                    title: qsTr("Open the Spotify developer dashboard")
                    detail: qsTr("It opens in your browser. Log in with your usual Spotify account. The first time, Spotify asks you to accept its developer terms: read and accept them yourself.")
                    Button { objectName: "openDashboardButton"; variant: "tonal"; text: qsTr("Open the dashboard"); onClicked: page.service.openDeveloperDashboard() }
                }
                GuideStep {
                    width: guide.width
                    number: 2
                    title: qsTr("Click \"Create app\" and fill in the form")
                    detail: qsTr("App name: anything, for example \"My Unrecorded\". App description: anything, for example \"Moving my music\". Website: leave it empty.")
                }
                GuideStep {
                    width: guide.width
                    number: 3
                    title: qsTr("Paste this into \"Redirect URIs\" and click Add")
                    detail: qsTr("Copy it exactly, including the numbers. It points back to this PC only.")
                    Row {
                        spacing: Theme.spacing.s
                        Rectangle {
                            width: redirectText.implicitWidth + Theme.spacing.m * 2
                            height: 36
                            radius: Theme.radius.m
                            color: Theme.surfaceRaised
                            Label { id: redirectText; objectName: "redirectUriText"; anchors.centerIn: parent; text: page.service.redirectUri || "" }
                        }
                        Button {
                            objectName: "copyRedirectButton"
                            variant: "tonal"
                            text: page.copied ? qsTr("Copied") : qsTr("Copy")
                            onClicked: { page.service.copyRedirectUri(); page.copied = true }
                        }
                    }
                }
                GuideStep {
                    width: guide.width
                    number: 4
                    title: qsTr("Tick \"Web API\", accept the terms, and click Save")
                    detail: qsTr("Spotify asks which APIs you'll use: Web API is the only one needed. Then tick the box to accept Spotify's Developer Terms of Service (that's your decision) and save.")
                }
                GuideStep {
                    width: guide.width
                    number: 5
                    title: qsTr("Open the app's Settings and copy the Client ID")
                    detail: qsTr("On your new app's page, click Settings. The Client ID is a line of 32 letters and numbers. Don't copy the Client secret: it isn't needed.")
                }
                GuideStep {
                    width: guide.width
                    number: 6
                    title: qsTr("Paste the Client ID here")
                    TextField {
                        id: clientIdField
                        objectName: "clientIdField"
                        width: Math.min(parent.width, 420)
                        placeholderText: qsTr("For example 1a2b3c4d…")
                        accessibleName: qsTr("Spotify client id")
                        maximumLength: 64
                        text: page.setting("migration.spotify_client_id") || ""
                        error: text.trim() !== "" && !page.service.isValidClientId(text.trim().toLowerCase())
                        onAccepted: if (saveClientId.enabled) saveClientId.clicked()
                    }
                    Label {
                        width: parent.width
                        visible: clientIdField.error
                        wrapMode: Text.Wrap
                        color: Theme.danger
                        text: qsTr("That doesn't look like a Client ID: it should be 32 characters, only 0-9 and a-f.")
                    }
                    Button {
                        id: saveClientId
                        objectName: "saveClientIdButton"
                        text: qsTr("Save and test the connection")
                        enabled: clientIdField.text.trim() !== "" && !clientIdField.error && !page.st.connecting
                        onClicked: {
                            const problem = AppSettings.setValue("migration.spotify_client_id", clientIdField.text.trim())
                            if (problem !== "") {
                                EngineBridge.showToast(problem)
                                return
                            }
                            page.editingClientId = false
                            page.service.settingsUpdated()
                            page.service.connectSpotify()
                        }
                    }
                }
                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    role: "caption"
                    secondary: true
                    text: qsTr("Good to know: Spotify keeps new developer apps in \"development mode\". That only works for the app's owner (and a few people the owner adds by hand), and the owner needs Spotify Premium. That's why each person makes their own app: it's free. No Premium, or rather not do this? Use the import below instead.")
                }
            }

            // A client id is saved: sign in (this is the connection test)
            Column {
                objectName: "connectRow"
                width: parent.width
                spacing: Theme.spacing.s
                visible: page.st.spotifyConnected !== true && page.hasClientId && !page.editingClientId
                Label { width: parent.width; wrapMode: Text.Wrap; secondary: true; text: qsTr("Your Spotify app is set up. Connect to sign in: Spotify's page opens in your browser, then come back here.") }
                Row {
                    spacing: Theme.spacing.s
                    Button {
                        objectName: "connectButton"
                        text: page.st.connecting ? qsTr("Waiting for the browser…") : qsTr("Connect Spotify")
                        enabled: !page.st.connecting
                        onClicked: page.service.connectSpotify()
                    }
                    Button { variant: "text"; visible: page.st.connecting === true; text: qsTr("Cancel"); onClicked: page.service.cancelConnect() }
                    Button { objectName: "showStepsButton"; variant: "text"; visible: page.st.connecting !== true; text: qsTr("Show the setup steps"); onClicked: page.editingClientId = true }
                }
                Label {
                    width: parent.width
                    visible: page.st.connecting === true
                    wrapMode: Text.Wrap
                    role: "caption"
                    secondary: true
                    text: qsTr("If Spotify says \"Invalid redirect URI\", check step 3: the Redirect URI must be %1 exactly.").arg(page.service.redirectUri || "")
                }
            }
        }

        Panel {
            objectName: "exportCard"
            Label { role: "title"; text: qsTr("Or import your Spotify data (no developer app)") }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                secondary: true
                text: qsTr("Spotify will send you a copy of your library. Nothing to set up and no limits, but it's read only (no two-way sync) and Spotify takes a few days to prepare it.")
            }
            Column {
                objectName: "exportSteps"
                width: parent.width
                spacing: Theme.spacing.xs
                Label { width: parent.width; wrapMode: Text.Wrap; text: qsTr("1. Open Spotify's privacy page and log in.") }
                Label { width: parent.width; wrapMode: Text.Wrap; text: qsTr("2. Under \"Download your data\", tick \"Account data\" and click \"Request data\". Confirm with the link Spotify emails you.") }
                Label { width: parent.width; wrapMode: Text.Wrap; text: qsTr("3. Wait for Spotify's second email (usually within 5 days) and download the ZIP file.") }
                Label { width: parent.width; wrapMode: Text.Wrap; text: qsTr("4. Extract the ZIP, then choose the extracted folder here (the one with YourLibrary.json and Playlist1.json in it).") }
            }
            Row {
                spacing: Theme.spacing.s
                Button { objectName: "openExportPageButton"; variant: "tonal"; text: qsTr("Open the privacy page"); onClicked: page.service.openExportPage() }
                Button {
                    objectName: "chooseExportButton"
                    variant: "tonal"
                    text: qsTr("Choose folder…")
                    enabled: !page.jobActive
                    onClicked: exportFolder.open()
                }
            }
        }
        Row {
            spacing: Theme.spacing.s
            visible: page.st.loadingSource === true
            Spinner { width: 20; height: 20 }
            Label { text: page.st.sourceProgress || qsTr("Reading…") }
        }

        // --- 2. What to migrate ---
        Label { role: "headline"; visible: page.hasSource && !page.hasJob; text: qsTr("2. Choose what to bring over") }
        Panel {
            objectName: "selectionCard"
            visible: page.hasSource && !page.hasJob
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                secondary: true
                text: qsTr("From %1: %2, %3, %4, %5.").arg(page.source.origin === "api" ? qsTr("Spotify") : qsTr("your Spotify data"))
                          .arg(page.plural(page.source.liked || 0, qsTr("%1 liked song"), qsTr("%1 liked songs")))
                          .arg(page.plural((page.source.playlists || []).length, qsTr("%1 playlist"), qsTr("%1 playlists")))
                          .arg(page.plural(page.source.albums || 0, qsTr("%1 album"), qsTr("%1 albums")))
                          .arg(page.plural(page.source.artists || 0, qsTr("%1 artist"), qsTr("%1 artists")))
            }
            Toggle {
                id: likedToggle
                objectName: "likedToggle"
                width: parent.width
                checked: true
                text: qsTr("Liked Songs (%1) as YouTube Music likes").arg(page.source.liked || 0)
            }
            Toggle {
                id: playlistsToggle
                objectName: "playlistsToggle"
                width: parent.width
                checked: true
                text: qsTr("Playlists, as new private playlists")
                info: qsTr("Each one becomes a private YouTube Music playlist with the same name. Running the migration again adds only what is missing.")
            }
            Column {
                width: parent.width
                visible: playlistsToggle.checked
                leftPadding: Theme.spacing.l
                spacing: Theme.spacing.xs
                Repeater {
                    model: page.source.playlists || []
                    delegate: Toggle {
                        required property var modelData
                        required property int index
                        width: column.width - Theme.spacing.l * 4
                        enabled: modelData.readable
                        checked: modelData.readable && !page.unpicked[index]
                        text: modelData.readable ? qsTr("%1 (%2)").arg(modelData.name).arg(modelData.tracks)
                                                 : qsTr("%1 (only in the data export: Spotify withholds playlists you don't own)").arg(modelData.name)
                        onToggled: {
                            const copy = Object.assign({}, page.unpicked)
                            copy[index] = !checked
                            page.unpicked = copy
                        }
                    }
                }
            }
            Toggle {
                id: albumsToggle
                width: parent.width
                text: qsTr("Saved albums (%1) to your library").arg(page.source.albums || 0)
            }
            Toggle {
                id: artistsToggle
                width: parent.width
                text: qsTr("Followed artists (%1) as subscriptions").arg(page.source.artists || 0)
            }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                role: "caption"
                secondary: true
                visible: (page.source.skipped || 0) > 0
                text: qsTr("%1 rows were skipped (podcasts, local files, unreadable rows).").arg(page.source.skipped || 0)
            }
            Label {
                objectName: "estimateLabel"
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("Up to %1 songs to find. Songs already in your library are skipped. This takes %2 and keeps going in the background; you can pause it any time.")
                          .arg(Number(page.selectedSongs()).toLocaleString(Qt.locale(), "f", 0)).arg(page.estimate(page.selectedSongs()))
            }
            Button {
                objectName: "startButton"
                text: qsTr("Start migration")
                iconName: "play"
                enabled: likedToggle.checked || playlistsToggle.checked || albumsToggle.checked || artistsToggle.checked
                onClicked: page.service.startMigration({ liked: likedToggle.checked, playlists: playlistsToggle.checked, playlistIndexes: page.pickedPlaylists(),
                                                         albums: albumsToggle.checked, artists: artistsToggle.checked })
            }
        }

        // --- Progress ---
        Panel {
            objectName: "progressCard"
            visible: page.hasJob
            Row {
                spacing: Theme.spacing.s
                Spinner { width: 20; height: 20; visible: page.st.running === true }
                Label { role: "title"; text: page.phaseLabel(page.phase) + (page.st.paused && page.jobActive ? qsTr(" (paused)") : "") }
            }
            Bar { width: parent.width; value: page.progress() }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("%1 of %2 songs found · %3 to check · %4 not found · %5 skipped").arg(page.counts.matched || 0).arg(page.counts.songs || 0)
                          .arg(page.counts.uncertain || 0).arg(page.counts.notFound || 0).arg(page.counts.skipped || 0)
            }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                secondary: true
                visible: (page.counts.toWrite || 0) > 0 || (page.counts.albumsTotal || 0) > 0 || (page.counts.artistsTotal || 0) > 0
                text: qsTr("Added %1 of %2 · playlists %3/%4 · albums %5/%6 · artists %7/%8").arg(page.counts.written || 0).arg(page.counts.toWrite || 0)
                          .arg(page.counts.playlistsDone || 0).arg(page.counts.playlistsTotal || 0).arg(page.counts.albumsDone || 0).arg(page.counts.albumsTotal || 0)
                          .arg(page.counts.artistsDone || 0).arg(page.counts.artistsTotal || 0)
            }
            Label {
                width: parent.width
                visible: (page.st.currentItem || "") !== ""
                role: "caption"
                secondary: true
                text: page.st.currentItem || ""
            }
            Label {
                width: parent.width
                visible: (page.st.lastError || "") !== ""
                wrapMode: Text.Wrap
                color: Theme.danger
                text: page.st.lastError || ""
            }
            Row {
                spacing: Theme.spacing.s
                Button { objectName: "pauseButton"; visible: page.jobActive && !page.st.paused; variant: "tonal"; text: qsTr("Pause"); onClicked: page.service.pause() }
                Button { objectName: "resumeButton"; visible: page.jobActive && page.st.paused === true; text: qsTr("Resume"); onClicked: page.service.resume() }
                Button { visible: page.jobActive; variant: "text"; text: qsTr("Cancel"); onClicked: page.service.cancel() }
                Button { visible: !page.jobActive; variant: "tonal"; text: qsTr("Start over"); onClicked: page.service.clearJob() }
            }
        }

        // --- Review ---
        Label { role: "headline"; visible: page.review.length > 0; text: qsTr("Songs to check (%1)").arg(page.review.length) }
        Label {
            width: parent.width
            visible: page.review.length > 0
            wrapMode: Text.Wrap
            secondary: true
            text: qsTr("These weren't a clear match. Pick the right version, search yourself, or skip the song. Nothing is added until you press \"Add the chosen songs\".")
        }
        Repeater {
            model: page.review
            delegate: Panel {
                id: reviewCard
                objectName: "reviewItem"
                required property var modelData
                spacing: Theme.spacing.s
                readonly property var shown: page.searchResults[modelData.key] || modelData.candidates || []
                Row {
                    width: parent.width
                    spacing: Theme.spacing.s
                    Label {
                        width: parent.width - badge.width - Theme.spacing.s
                        role: "title"
                        text: reviewCard.modelData.title + (reviewCard.modelData.artists ? " · " + reviewCard.modelData.artists : "")
                    }
                    Rectangle {
                        id: badge
                        width: badgeText.implicitWidth + Theme.spacing.m
                        height: badgeText.implicitHeight + 4
                        radius: Theme.radius.pill
                        color: Theme.surfaceRaised
                        Label {
                            id: badgeText
                            anchors.centerIn: parent
                            role: "caption"
                            text: reviewCard.modelData.confidence === "uncertain" ? qsTr("Not sure") : qsTr("Not found")
                        }
                    }
                }
                Repeater {
                    model: reviewCard.shown
                    delegate: Item {
                        required property var modelData
                        width: reviewCard.width - Theme.spacing.l * 2
                        height: 40
                        Label {
                            anchors.left: parent.left
                            anchors.right: useButton.left
                            anchors.rightMargin: Theme.spacing.s
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.title + " · " + modelData.artists + (modelData.album ? " · " + modelData.album : "")
                                  + (modelData.duration ? "  " + page.formatDuration(modelData.duration) : "") + (modelData.explicit ? qsTr("  (explicit)") : "")
                        }
                        Button {
                            id: useButton
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            variant: "tonal"
                            text: qsTr("Use this")
                            onClicked: page.service.resolveReview(reviewCard.modelData.key, modelData.videoId)
                        }
                    }
                }
                Row {
                    spacing: Theme.spacing.s
                    TextField {
                        id: searchField
                        width: 320
                        placeholderText: qsTr("Search YouTube Music yourself")
                        text: reviewCard.modelData.title + " " + reviewCard.modelData.artists
                        maximumLength: 150
                        onAccepted: page.service.searchForReview(reviewCard.modelData.key, text)
                    }
                    Button { variant: "tonal"; text: qsTr("Search"); onClicked: page.service.searchForReview(reviewCard.modelData.key, searchField.text) }
                    Button { variant: "text"; text: qsTr("Skip this song"); onClicked: page.service.resolveReview(reviewCard.modelData.key, "") }
                }
            }
        }
        Button {
            objectName: "applyReviewButton"
            visible: page.hasJob && (page.phase === "review" || page.phase === "done") && (page.counts.matched || 0) > 0
            text: qsTr("Add the chosen songs")
            onClicked: page.service.applyReview()
        }

        // --- Two-way sync ---
        Label { role: "headline"; text: qsTr("Two-way sync") }
        Panel {
            objectName: "syncCard"
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                secondary: true
                text: qsTr("Optional, off until you turn it on. While Unrecorded runs (also in the tray), a song you add or remove in one app is added or removed in the other. It runs on this PC only: no server ever holds your accounts.")
            }
            Label {
                width: parent.width
                visible: page.st.spotifyConnected !== true
                wrapMode: Text.Wrap
                text: qsTr("Connect Spotify above first: sync needs to read and change it (the data export is read only).")
            }

            // Set up (no pairs yet, or adding more)
            Column {
                width: parent.width
                spacing: Theme.spacing.m
                visible: page.st.spotifyConnected === true && page.pairs.length === 0 && !page.st.setupPending
                Label { role: "title"; text: qsTr("Which side wins at the start?") }
                SegmentedControl {
                    id: modeControl
                    objectName: "syncModeControl"
                    accessibleName: qsTr("Source of truth")
                    model: [qsTr("Spotify"), qsTr("YouTube Music"), qsTr("Keep both")]
                    currentIndex: page.syncMode === "spotify" ? 0 : page.syncMode === "ytm" ? 1 : 2
                    onActivated: (i) => page.syncMode = ["spotify", "ytm", "merge"][i]
                }
                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    secondary: true
                    text: page.syncMode === "spotify" ? qsTr("YouTube Music is made to match Spotify: missing songs are added there and songs only on YouTube Music are removed.")
                        : page.syncMode === "ytm" ? qsTr("Spotify is made to match YouTube Music: missing songs are added there and songs only on Spotify are removed.")
                        : qsTr("Songs on only one side are added to the other. Nothing is removed. Best right after a migration.")
                }
                Toggle {
                    objectName: "syncLikedToggle"
                    width: parent.width
                    checked: page.syncLiked
                    text: qsTr("Liked Songs on both sides")
                    onToggled: page.syncLiked = checked
                }
                Label { text: qsTr("Playlists to keep in sync"); visible: (page.source.playlists || []).length > 0 }
                Repeater {
                    model: page.playlistPairs
                    delegate: Row {
                        required property var modelData
                        required property int index
                        spacing: Theme.spacing.s
                        Label { anchors.verticalCenter: parent.verticalCenter; text: modelData.name + " ↔ " + modelData.ytmTitle }
                        IconButton {
                            iconName: "close"
                            Accessible.name: qsTr("Remove this pair")
                            onClicked: { const copy = page.playlistPairs.slice(); copy.splice(index, 1); page.playlistPairs = copy }
                        }
                    }
                }
                Row {
                    spacing: Theme.spacing.s
                    visible: page.source.origin === "api" && (page.source.playlists || []).length > 0
                    Select {
                        id: spotifyPick
                        width: 240
                        accessibleName: qsTr("Spotify playlist")
                        model: (page.source.playlists || []).filter((p) => p.owned && p.readable && p.spotifyId).map((p) => ({ value: p.spotifyId, label: p.name }))
                    }
                    Select {
                        id: ytmPick
                        width: 240
                        accessibleName: qsTr("YouTube Music playlist")
                        model: (page.service.ytmPlaylists || []).map((p) => ({ value: p.id, label: p.title }))
                    }
                    Button {
                        variant: "tonal"
                        text: qsTr("Pair")
                        enabled: spotifyPick.currentIndex >= 0 && ytmPick.currentIndex >= 0
                        onClicked: {
                            const s = spotifyPick.model[spotifyPick.currentIndex]
                            const y = ytmPick.model[ytmPick.currentIndex]
                            page.playlistPairs = page.playlistPairs.concat([{ spotifyId: s.value, ytmId: y.value, name: s.label, ytmTitle: y.label }])
                        }
                    }
                }
                Button {
                    objectName: "previewSyncButton"
                    text: page.st.syncBusy ? qsTr("Comparing both sides…") : qsTr("Preview the changes")
                    enabled: !page.st.syncBusy && (page.syncLiked || page.playlistPairs.length > 0)
                    onClicked: {
                        const list = page.syncLiked ? [{ liked: true }] : []
                        page.service.previewSync(page.syncMode, list.concat(page.playlistPairs))
                    }
                }
            }

            // The setup preview: nothing has changed yet
            Column {
                objectName: "syncPreview"
                width: parent.width
                spacing: Theme.spacing.m
                visible: page.st.setupPending === true
                Label { role: "title"; text: qsTr("What turning on sync will change") }
                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    secondary: true
                    text: qsTr("Nothing has changed yet. Both sides are saved to a snapshot on this PC before anything is removed.")
                }
                Repeater {
                    model: page.setupPairs
                    delegate: Column {
                        required property var modelData
                        width: parent.width
                        spacing: Theme.spacing.xs
                        Label { role: "title"; text: modelData.name + "  ·  " + qsTr("%1 to add, %2 to remove").arg(modelData.pendingAdds).arg(modelData.pendingRemoves) }
                        Repeater {
                            model: modelData.pending.slice(0, 12)
                            delegate: Label {
                                required property var modelData
                                width: column.width - Theme.spacing.l * 2
                                color: modelData.op.indexOf("remove") === 0 ? Theme.danger : Theme.textPrimary
                                text: page.opText(modelData.op) + ": " + modelData.title + (modelData.artists ? " · " + modelData.artists : "")
                            }
                        }
                        Label {
                            visible: modelData.pending.length > 12
                            secondary: true
                            text: qsTr("…and %1 more").arg(modelData.pendingAdds + modelData.pendingRemoves - 12)
                        }
                        Label {
                            visible: modelData.unmatched > 0
                            secondary: true
                            wrapMode: Text.Wrap
                            width: parent.width
                            text: qsTr("%1 songs have no match on the other side and are left alone.").arg(modelData.unmatched)
                        }
                    }
                }
                Toggle {
                    id: understood
                    objectName: "understoodToggle"
                    width: parent.width
                    visible: page.totalRemovals(page.setupPairs) > 0
                    checked: page.understoodRemovals
                    text: qsTr("I understand %1 songs will be removed").arg(page.totalRemovals(page.setupPairs))
                    onToggled: page.understoodRemovals = checked
                }
                Row {
                    spacing: Theme.spacing.s
                    Button {
                        objectName: "confirmSyncButton"
                        text: qsTr("Apply and turn on sync")
                        enabled: !page.st.syncBusy && (page.totalRemovals(page.setupPairs) === 0 || page.understoodRemovals)
                        onClicked: { page.understoodRemovals = false; page.service.confirmSync() }
                    }
                    Button { variant: "text"; text: qsTr("Discard"); onClicked: { page.understoodRemovals = false; page.service.discardSync() } }
                }
            }

            // Running
            Column {
                width: parent.width
                spacing: Theme.spacing.m
                visible: page.pairs.length > 0
                Toggle {
                    objectName: "syncEnabledToggle"
                    width: parent.width
                    checked: page.st.syncEnabled === true
                    text: qsTr("Two-way sync")
                    info: qsTr("Checks both sides every few minutes while the app runs. A sync that would remove many songs at once waits for you instead.")
                    onToggled: page.service.setSyncEnabled(checked)
                }
                Row {
                    spacing: Theme.spacing.s
                    Label { anchors.verticalCenter: parent.verticalCenter; text: qsTr("Check every") }
                    Select {
                        width: 180
                        accessibleName: qsTr("Check every")
                        model: [{ value: 5, label: qsTr("5 minutes") }, { value: 15, label: qsTr("15 minutes") }, { value: 60, label: qsTr("hour") }, { value: 360, label: qsTr("6 hours") }]
                        selectedValue: page.st.pollMinutes || 15
                        onPicked: (v) => page.service.setPollMinutes(v)
                    }
                    Button { variant: "tonal"; text: qsTr("Sync now"); enabled: page.st.syncEnabled === true && !page.st.syncBusy; onClicked: page.service.syncNow() }
                    Button { variant: "text"; text: qsTr("Preview"); enabled: !page.st.syncBusy; onClicked: page.service.previewSyncNow() }
                }
                Repeater {
                    model: page.pairs
                    delegate: Rectangle {
                        id: pairRow
                        required property var modelData
                        width: parent.width
                        height: pairBody.implicitHeight + Theme.spacing.m * 2
                        radius: Theme.radius.m
                        color: Theme.surfaceRaised
                        Column {
                            id: pairBody
                            x: Theme.spacing.m
                            y: Theme.spacing.m
                            width: parent.width - Theme.spacing.m * 2
                            spacing: Theme.spacing.xs
                            Label { role: "title"; text: pairRow.modelData.name + "  ·  " + qsTr("%1 linked").arg(pairRow.modelData.linked) }
                            Label {
                                width: parent.width
                                wrapMode: Text.Wrap
                                secondary: pairRow.modelData.status !== "needs_confirmation" && pairRow.modelData.status !== "error"
                                color: pairRow.modelData.status === "needs_confirmation" || pairRow.modelData.status === "error" ? Theme.danger : Theme.textSecondary
                                text: pairRow.modelData.statusText || ""
                            }
                            Row {
                                spacing: Theme.spacing.s
                                visible: pairRow.modelData.status === "needs_confirmation"
                                Button { text: qsTr("Apply %1 changes").arg(pairRow.modelData.pendingAdds + pairRow.modelData.pendingRemoves); onClicked: page.service.resolvePending(pairRow.modelData.id, true) }
                                Button { variant: "tonal"; text: qsTr("Don't, pause this pair"); onClicked: page.service.resolvePending(pairRow.modelData.id, false) }
                            }
                            Row {
                                spacing: Theme.spacing.s
                                Button { variant: "text"; visible: pairRow.modelData.canUndo; text: qsTr("Undo last sync"); onClicked: page.service.undoLastSync(pairRow.modelData.id) }
                                Button { variant: "text"; text: qsTr("Stop syncing this"); onClicked: page.service.removePair(pairRow.modelData.id) }
                            }
                        }
                    }
                }
            }
        }
    }
}
