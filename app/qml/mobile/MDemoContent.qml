import QtQuick

// Made-up content for the desktop preview and the QML tests (ADR-0281): the shell and its
// components can be seen and exercised before the real pages (14.6) and without an engine or an
// account. Our own invented names; tints stand in for artwork (no YouTube assets).
QtObject {
    /** Library, playlist, album and artist fixtures (14.6.3, 14.6.4; ADR-0305). */
    readonly property MLibraryFixtures library: MLibraryFixtures {}
    readonly property var moods: ["Relax", "Energise", "Focus", "Workout", "Commute", "Sleep", "Party", "Romance", "Sad", "Feel good"]
    readonly property var quickPicks: [
        { videoId: "demo1", title: "Paper Lanterns", artistsText: "Ivy Marlowe", durationLabel: "3:41", tint: "#7a4b9e" },
        { videoId: "demo2", title: "Northbound Static", artistsText: "The Lowlights", durationLabel: "4:05", tint: "#2f6f8f" },
        { videoId: "demo3", title: "Glasshouse", artistsText: "Ottilie & the Fog", durationLabel: "2:58", tint: "#9a5a2f" },
        { videoId: "demo4", title: "A Slow Year (Live at the Old Mill)", artistsText: "Benedikt Saar, Juno Reyes", durationLabel: "5:12", tint: "#3d7a4f" }
    ]
    readonly property var shelves: [
        { title: "Listen again", kind: "album", items: [
            { title: "Harbour Lights", subtitle: "Album · Ivy Marlowe", tint: "#b0485a" },
            { title: "Low Tide Radio", subtitle: "Playlist · 48 songs", tint: "#2f5f9f" },
            { title: "Copper Sun", subtitle: "Album · The Lowlights", tint: "#a7782f" },
            { title: "Night Swim", subtitle: "Single · Juno Reyes", tint: "#30707a" },
            { title: "Static Bloom", subtitle: "EP · Ottilie & the Fog", tint: "#6a4f9a" }
        ] },
        { title: "Artists you follow", kind: "artist", items: [
            { title: "Ivy Marlowe", subtitle: "1.2M listeners", tint: "#8a3f6a" },
            { title: "The Lowlights", subtitle: "640K listeners", tint: "#3a6a5a" },
            { title: "Juno Reyes", subtitle: "2.4M listeners", tint: "#7a5a2a" },
            { title: "Benedikt Saar", subtitle: "98K listeners", tint: "#4a4a8a" }
        ] },
        { title: "Mixed for you", kind: "playlist", items: [
            { title: "Morning Mix", subtitle: "Ivy Marlowe, The Lowlights and more", tint: "#c0703a" },
            { title: "Deep Focus", subtitle: "Instrumental and quiet", tint: "#2a5a7a" },
            { title: "Drive Mix", subtitle: "Juno Reyes, Ottilie & the Fog", tint: "#9a3a4a" }
        ] }
    ]
    readonly property var recentSearches: ["ivy marlowe", "night swim", "lofi for studying"]
    readonly property var libraryRows: [
        { title: "Liked songs", subtitle: "Auto playlist · 1,204 songs", icon: "thumb-up", tint: "#b0485a" },
        { title: "Downloads", subtitle: "86 songs · 412 MB", icon: "downloaded", tint: "#2f6f8f" },
        { title: "Road trip 2026", subtitle: "Playlist · You · 52 songs", tint: "#9a5a2f" },
        { title: "Harbour Lights", subtitle: "Album · Ivy Marlowe", tint: "#7a4b9e" },
        { title: "Late night", subtitle: "Playlist · You · 31 songs", tint: "#3d7a4f" },
        { title: "Juno Reyes", subtitle: "Artist", round: true, tint: "#7a5a2a" }
    ]
}
