import QtQuick
import YtmDesktop

// Made-up library, playlists, albums and artists for ytm-mobile-preview and the QML tests
// (14.6.3, 14.6.4; ADR-0305). The phone pages read the real models (LibraryModel,
// CollectionPageModel, ArtistPageModel, ShelfPageModel, Actions); when the shell's demo content
// carries these fixtures, each page asks for a stand-in of the same shape instead (a
// MapListModel with the same properties and functions), so nothing needs an engine, an account
// or the network. Our own invented names; tints stand in for artwork (no YouTube assets).
//
// Every stand-in records what was asked of it in `lastAction` ("play:3", "shuffle", "move:0:2"),
// so tests can check a button reached the model.
QtObject {
    id: fx
    /** The fixtures act signed in (EngineBridge.signedIn is false with no engine). */
    readonly property bool signedIn: true

    // --- Songs ---
    readonly property var songs: [
        { videoId: "fxPaper0001", title: "Paper Lanterns", artist: "Ivy Marlowe", album: "Harbour Lights", length: 221, tint: "#7a4b9e" },
        { videoId: "fxNorth0002", title: "Northbound Static", artist: "The Lowlights", album: "Copper Sun", length: 245, tint: "#2f6f8f" },
        { videoId: "fxGlass0003", title: "Glasshouse", artist: "Ottilie & the Fog", album: "Static Bloom", length: 178, tint: "#9a5a2f" },
        { videoId: "fxSlowY0004", title: "A Slow Year (Live at the Old Mill)", artist: "Benedikt Saar", album: "Old Mill Sessions", length: 312, tint: "#3d7a4f" },
        { videoId: "fxNight0005", title: "Night Swim", artist: "Juno Reyes", album: "Night Swim", length: 199, tint: "#30707a" },
        { videoId: "fxHarbo0006", title: "Harbour Lights", artist: "Ivy Marlowe", album: "Harbour Lights", length: 264, tint: "#b0485a" },
        { videoId: "fxCoppe0007", title: "Copper Sun", artist: "The Lowlights", album: "Copper Sun", length: 233, tint: "#a7782f" },
        { videoId: "fxSaltw0008", title: "Saltwater Hymn", artist: "Ivy Marlowe", album: "Harbour Lights", length: 207, tint: "#6a4f9a" },
        { videoId: "fxRadio0009", title: "Radio Silence", artist: "Juno Reyes", album: "Night Swim", length: 186, tint: "#4a4a8a" },
        { videoId: "fxFoxgl0010", title: "Foxglove", artist: "Ottilie & the Fog", album: "Static Bloom", length: 241, tint: "#8a3f6a" },
        { videoId: "fxTramL0011", title: "Last Tram Home", artist: "Benedikt Saar", album: "Old Mill Sessions", length: 275, tint: "#3a6a5a" },
        { videoId: "fxEmber0012", title: "Embers in the Snow", artist: "The Lowlights", album: "Copper Sun", length: 222, tint: "#c0703a" },
        { videoId: "fxTides0013", title: "Tidewater", artist: "Ivy Marlowe", album: "Harbour Lights", length: 254, tint: "#2a5a7a" },
        { videoId: "fxMothL0014", title: "Moth Light", artist: "Juno Reyes", album: "Night Swim", length: 168, tint: "#9a3a4a" }
    ]
    function channelOf(name) { return "UCfx" + name.replace(/[^A-Za-z]/g, "").padEnd(20, "0").substring(0, 20) }
    function label(seconds) { return Math.floor(seconds / 60) + ":" + String(seconds % 60).padStart(2, "0") }
    /** A song as a track row (Convert::ToVariant(Track) keys). */
    function track(song, index, owned) {
        return {
            videoId: song.videoId, title: song.title, artists: [{ id: channelOf(song.artist), name: song.artist }], artistsText: song.artist,
            albumId: "MPREb_fx" + song.album.replace(/[^A-Za-z]/g, ""), albumName: song.album, "duration": song.length, // quoted so the motion-token lint (ADR-0150) skips it
            durationLabel: label(song.length), explicit: false, thumbnail: "", setVideoId: owned ? "fxSet" + song.videoId + index : "",
            like: "none", available: true, playable: true, sourceIndex: index, downloaded: downloads.some(d => d.videoId === song.videoId), tint: song.tint
        }
    }
    function pick(indexes) { return indexes.map(i => songs[i % songs.length]) }

    // --- Collections ---
    readonly property var collections: ({
        "LM": { title: "Liked music", kind: "playlist", owner: "Auto playlist", owned: false, tint: "#b0485a", songs: [0, 4, 2, 6, 9, 11, 13, 1, 3, 5, 7, 8] },
        "PLfxRoadTrip2026": { title: "Road trip 2026", kind: "playlist", owner: "You", owned: true, privacy: "PRIVATE", tint: "#9a5a2f", songs: [1, 6, 11, 4, 8, 0, 3, 12, 10, 2, 13, 9],
                              description: "Windows down, somewhere between the coast and the mountains." },
        "PLfxLateNight": { title: "Late night", kind: "playlist", owner: "You", owned: true, privacy: "UNLISTED", tint: "#3d7a4f", songs: [8, 13, 4, 9, 2] },
        "PLfxRainySunday": { title: "Rainy Sunday", kind: "playlist", owner: "Ottilie & the Fog", owned: false, tint: "#2a5a7a", songs: [2, 9, 12, 7, 3, 10] },
        "MPREb_fxHarbourLights": { title: "Harbour Lights", kind: "album", owner: "Ivy Marlowe", year: "2026", tint: "#b0485a", songs: [0, 5, 7, 12],
                                   description: "Ivy Marlowe's third record, written in a lighthouse keeper's cottage over one long winter." },
        "MPREb_fxCopperSun": { title: "Copper Sun", kind: "album", owner: "The Lowlights", year: "2025", tint: "#a7782f", songs: [1, 6, 11] }
    })
    /** Header and tracks for (kind, id); an unknown id becomes a made-up list named after `seed.title`. */
    function collection(kind, id, seed) {
        const known = collections[id]
        const c = known || { title: seed.title || qsTr("Untitled"), kind: kind, owner: seed.subtitle || "", owned: seed.yours === true, tint: seed.tint || "#4a4a8a", songs: [0, 1, 2, 3, 4, 5, 6, 7] }
        const tracks = pick(c.songs).map((s, i) => track(s, i, c.owned))
        const seconds = tracks.reduce((sum, t) => sum + t.duration, 0)
        const ownerArtist = c.kind === "album" ? channelOf(c.owner) : ""
        return {
            header: {
                kind: c.kind, title: c.title, owner: c.owner, ownerId: ownerArtist, year: c.year || "", owned: c.owned === true,
                privacy: c.privacy || "", trackCount: tracks.length, durationLabel: Math.round(seconds / 60) + " min",
                description: c.description || "", thumbnail: "", tint: c.tint, playlistId: c.kind === "playlist" ? id : "",
                typeLabel: c.kind === "album" ? qsTr("Album") : qsTr("Playlist"),
                moreShelves: c.kind === "album" ? [{ title: qsTr("More by %1").arg(c.owner), moreBrowseId: "", cards: albumCards.filter(a => a.title !== c.title) }] : []
            },
            tracks: tracks
        }
    }

    // --- The library (LibraryModel sections) ---
    readonly property var playlistCards: [
        { kind: "playlist", title: "Liked music", subtitle: "Auto playlist", browseId: "VLLM", playlistId: "LM", trackCount: 1204, tint: "#b0485a" },
        { kind: "playlist", title: "Road trip 2026", subtitle: "You", browseId: "VLPLfxRoadTrip2026", playlistId: "PLfxRoadTrip2026", trackCount: 12, tint: "#9a5a2f" },
        { kind: "playlist", title: "Late night", subtitle: "You", browseId: "VLPLfxLateNight", playlistId: "PLfxLateNight", trackCount: 5, tint: "#3d7a4f" },
        { kind: "playlist", title: "Rainy Sunday", subtitle: "Ottilie & the Fog", browseId: "VLPLfxRainySunday", playlistId: "PLfxRainySunday", trackCount: 18, tint: "#2a5a7a" },
        { kind: "playlist", title: "Deep Focus", subtitle: "Unrecorded mixes", browseId: "VLPLfxDeepFocus", playlistId: "PLfxDeepFocus", trackCount: 64, tint: "#2f5f9f" }
    ]
    readonly property var albumCards: [
        { kind: "album", title: "Harbour Lights", subtitle: "Ivy Marlowe", browseId: "MPREb_fxHarbourLights", year: "2026", artists: [{ id: channelOf("Ivy Marlowe"), name: "Ivy Marlowe" }], tint: "#b0485a" },
        { kind: "album", title: "Copper Sun", subtitle: "The Lowlights", browseId: "MPREb_fxCopperSun", year: "2025", artists: [{ id: channelOf("The Lowlights"), name: "The Lowlights" }], tint: "#a7782f" },
        { kind: "album", title: "Static Bloom", subtitle: "Ottilie & the Fog", browseId: "MPREb_fxStaticBloom", year: "2024", artists: [{ id: channelOf("Ottilie & the Fog"), name: "Ottilie & the Fog" }], tint: "#6a4f9a" },
        { kind: "album", title: "Old Mill Sessions", subtitle: "Benedikt Saar", browseId: "MPREb_fxOldMill", year: "2023", artists: [{ id: channelOf("Benedikt Saar"), name: "Benedikt Saar" }], tint: "#3d7a4f" },
        { kind: "single", title: "Night Swim", subtitle: "Juno Reyes", browseId: "MPREb_fxNightSwim", year: "2026", artists: [{ id: channelOf("Juno Reyes"), name: "Juno Reyes" }], tint: "#30707a" }
    ]
    readonly property var artistCards: ["Ivy Marlowe", "Juno Reyes", "The Lowlights", "Ottilie & the Fog", "Benedikt Saar"].map((n, i) => ({
        kind: "artist", title: n, subtitle: ["1.2M subscribers", "2.4M subscribers", "640K subscribers", "310K subscribers", "98K subscribers"][i],
        browseId: channelOf(n), tint: ["#8a3f6a", "#7a5a2a", "#3a6a5a", "#6a4f9a", "#4a4a8a"][i] }))
    function librarySection(section) {
        switch (section) {
        case "playlists": return playlistCards
        case "albums": return albumCards
        case "artists": return artistCards
        case "subscriptions": return artistCards.slice(0, 3)
        case "songs": return songs.map((s, i) => track(s, i, false))
        default: return playlistCards.concat(albumCards, artistCards)
        }
    }

    // --- Playlists you can add to, and downloads ---
    readonly property var editablePlaylists: playlistCards.filter(p => p.subtitle === "You").map(p => ({ playlistId: p.playlistId, title: p.title, subtitle: qsTr("%1 songs").arg(p.trackCount), thumbnail: "", tint: p.tint }))
        .concat([{ playlistId: "PLfxGymNew", title: "Gym, new", subtitle: qsTr("%1 songs").arg(9), thumbnail: "", tint: "#c0703a" }])
    /** The videos of an owned playlist that are already in it (Actions.playlistDuplicates). */
    function playlistDuplicates(playlistId, ids) {
        const c = collections[playlistId]
        if (!c)
            return []
        const present = pick(c.songs).map(s => s.videoId)
        return ids.filter((id, i) => present.indexOf(id) >= 0 && ids.indexOf(id) === i)
    }
    /** What a page asked to play last ({tracks, index, title}): EngineBridge.playTracks for the fixtures. */
    property var lastPlay: null
    function playTracks(tracks, index, title) { lastPlay = { tracks: tracks, index: index, title: title } }
    /** What the Add to playlist sheet asked for last ({playlistId, title, ids} or {create, ids}). */
    property var lastAdd: null
    function addToPlaylist(playlistId, title, ids) { lastAdd = { playlistId: playlistId, title: title, ids: ids } }
    function createPlaylistWith(title, ids) { lastAdd = { create: title, ids: ids } }

    property var downloads: [0, 5, 7, 4, 13, 2].map((i, n) => {
        const s = songs[i]
        return { videoId: s.videoId, title: s.title, artistsText: s.artist, thumbnail: "", bytes: [4.1, 5.3, 3.9, 3.6, 3.2, 3.4][n] * 1048576, durationLabel: label(s.length), tint: s.tint }
    })
    /** Actions.downloadQueue and downloadSummary for the fixtures (empty until a scenario fills them). */
    property var downloadQueue: []
    property var downloadSummary: ({})
    /** Actions.setDownloaded(track, false) for the fixtures. */
    function removeDownload(videoId) { downloads = downloads.filter(d => d.videoId !== videoId) }
    function restoreDownload(row, at) {
        const copy = downloads.slice()
        copy.splice(Math.min(at, copy.length), 0, row)
        downloads = copy
    }

    // --- Artists ---
    function artist(channelId, seed) {
        const card = artistCards.find(a => a.browseId === channelId) || { title: seed.title || "Ivy Marlowe", subtitle: "1.2M subscribers", tint: seed.tint || "#8a3f6a" }
        const name = card.title
        const own = songs.filter(s => s.artist === name)
        const top = (own.length >= 3 ? own : songs.slice(0, 6)).concat(songs.slice(8, 11)).slice(0, 7).map((s, i) => track(s, i, false))
        return {
            header: {
                name: name, channelId: channelId, thumbnail: "", tint: card.tint, subscribers: card.subtitle.replace(" subscribers", ""),
                monthlyListeners: "3.4M monthly audience", subscribed: false, shuffleId: "RDfxShuffle", radioId: "RDfxRadio",
                description: qsTr("%1 makes slow-burning songs about harbours, night trains and the people who wait for them. Our own made-up artist for the preview.").arg(name)
            },
            shelves: [
                { kind: "songs", title: qsTr("Top songs"), moreBrowseId: "VLPLfxRoadTrip2026", moreBrowseParams: "", cards: [], tracks: top },
                { kind: "cards", title: qsTr("Albums"), moreBrowseId: channelId, moreBrowseParams: "fxAlbums", cards: albumCards.slice(0, 4), tracks: [] },
                { kind: "cards", title: qsTr("Singles & EPs"), moreBrowseId: channelId, moreBrowseParams: "fxSingles", cards: albumCards.slice(2).concat(albumCards.slice(0, 1)), tracks: [] },
                { kind: "cards", title: qsTr("Videos"), moreBrowseId: "", moreBrowseParams: "", tracks: [],
                  cards: songs.slice(0, 4).map(s => ({ kind: "video", title: s.title + " (Official video)", subtitle: s.artist, videoId: s.videoId, browseId: "", artists: [{ id: channelOf(s.artist), name: s.artist }], tint: s.tint })) },
                { kind: "artists", title: qsTr("Fans might also like"), moreBrowseId: "", moreBrowseParams: "", cards: artistCards.filter(a => a.title !== name), tracks: [] }
            ]
        }
    }
    /** "See all" pages: one grid shelf. */
    function seeAll(browseId, params, title) {
        const cards = params === "fxSingles" ? albumCards.slice(2).concat(albumCards) : albumCards.concat(albumCards.slice(0, 3).map(a => Object.assign({}, a, { title: a.title + " (Deluxe)", browseId: a.browseId + "D" })))
        return [{ title: title || qsTr("Albums"), strapline: "", moreBrowseId: "", moreBrowseParams: "", cards: cards, tracks: [] }]
    }

    // --- Stand-ins for the page models ---
    component Settler: Timer { interval: 600 }

    /** CollectionPageModel's shape. */
    component FakeCollection: MapListModel {
        id: fake
        property var source: null
        property string kind: "playlist"
        property string sourceId: ""
        property var seed: ({})
        property bool loading: false
        property string error: ""
        property bool loadingAll: false
        readonly property bool complete: !loading
        property string loadAllError: ""
        readonly property int loadedCount: count
        readonly property int expectedCount: count
        property var header: ({})
        property string filter: ""
        readonly property string filterSource: "page"
        readonly property int totalCount: count
        readonly property bool editable: header.owned === true
        readonly property int downloadedCount: 0
        property bool downloading: false
        property string lastAction: ""
        signal toast(string message)
        readonly property Timer settle: Settler { onTriggered: fake.loading = false }

        function load() {
            const c = source.collection(kind, sourceId, seed)
            header = c.header
            setRows(c.tracks)
        }
        function playAt(i) { lastAction = "play:" + i }
        function shuffleAll() { lastAction = "shuffle" }
        function startRadio() { lastAction = "radio" }
        function reload() { lastAction = "reload"; loading = true; settle.restart() }
        function retryLoadAll() { lastAction = "retryLoadAll" }
        function download() { lastAction = "download"; downloading = true }
        function removeDownload() { lastAction = "removeDownload"; downloading = false }
        function rename(title) {
            const t = String(title).trim()
            if (t === "")
                return
            lastAction = "rename:" + t
            header = Object.assign({}, header, { title: t })
        }
        function setPrivacy(p) { lastAction = "privacy:" + p; header = Object.assign({}, header, { privacy: p }) }
        function removeAt(i) {
            if (!editable || !removeRowAt(i))
                return
            lastAction = "remove:" + i
            header = Object.assign({}, header, { trackCount: count })
        }
        function move(from, to) {
            if (!editable || filter.trim() !== "")
                return
            if (moveRow(from, to))
                lastAction = "move:" + from + ":" + to
        }
    }
    /** LibraryModel's shape. */
    component FakeLibrary: MapListModel {
        id: lib
        property var source: null
        property string section: "playlists"
        property string filter: ""
        property string sort: "default"
        property int totalCount: 0
        property string lastAction: ""
        onSectionChanged: rebuild()
        onSortChanged: rebuild()
        function rebuild() {
            if (!source)
                return
            let rows = source.librarySection(section).slice()
            const key = sort === "artist" ? (section === "songs" ? "artistsText" : "subtitle") : sort === "album" ? "albumName" : sort === "year" ? "year" : "title"
            if (sort !== "default") {
                rows.sort((a, b) => String(a[key] || "").localeCompare(String(b[key] || "")))
                if (sort === "titleDesc" || sort === "year")
                    rows.reverse()
            }
            totalCount = rows.length
            setRows(rows)
        }
        function playAt(i) { lastAction = "play:" + i }
        function shuffleAll() { lastAction = "shuffle" }
    }
    /** ArtistPageModel's shape. */
    component FakeArtist: MapListModel {
        id: art
        property var source: null
        property string channelId: ""
        property var seed: ({})
        property bool loading: false
        property string error: ""
        property var header: ({})
        property string lastAction: ""
        signal toast(string message)
        readonly property Timer settle: Settler { onTriggered: art.loading = false }
        function load() {
            const a = source.artist(channelId, seed)
            header = a.header
            setRows(a.shelves)
        }
        function reload() { lastAction = "reload"; loading = true; settle.restart() }
        function setSubscribed(b) { lastAction = b ? "subscribe" : "unsubscribe"; header = Object.assign({}, header, { subscribed: b }) }
        function shuffle() { lastAction = "shuffle" }
        function radio() { lastAction = "radio" }
    }
    /** ShelfPageModel's shape (a browse page: "See all"). */
    component FakeShelves: MapListModel {
        id: shelves
        property var source: null
        property string browseId: ""
        property string browseParams: ""
        property string seedTitle: ""
        property bool loading: false
        property string error: ""
        readonly property string title: seedTitle
        property string lastAction: ""
        readonly property Timer settle: Settler { onTriggered: shelves.loading = false }
        function load() { setRows(source.seeAll(browseId, browseParams, seedTitle)) }
        function reload() { lastAction = "reload"; loading = true; settle.restart() }
    }

    readonly property Component collectionComponent: Component { FakeCollection {} }
    readonly property Component libraryComponent: Component { FakeLibrary {} }
    readonly property Component artistComponent: Component { FakeArtist {} }
    readonly property Component shelvesComponent: Component { FakeShelves {} }

    function makeCollection(parent, kind, sourceId, seed) {
        const m = collectionComponent.createObject(parent, { source: fx, kind: kind, sourceId: sourceId, seed: seed || {} })
        m.load()
        return m
    }
    function makeLibrary(parent, section) {
        const m = libraryComponent.createObject(parent, { source: fx })
        m.section = section
        m.rebuild()
        return m
    }
    function makeArtist(parent, channelId, seed) {
        const m = artistComponent.createObject(parent, { source: fx, channelId: channelId, seed: seed || {} })
        m.load()
        return m
    }
    function makeShelves(parent, browseId, params, title) {
        const m = shelvesComponent.createObject(parent, { source: fx, browseId: browseId, browseParams: params || "", seedTitle: title || "" })
        m.load()
        return m
    }
}
