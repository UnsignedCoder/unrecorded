pragma Singleton
import QtQuick

// The one entry point for context menus (plan 7.11). Any page, component or skin calls
//   ItemMenus.openTrack(track, item, x, y)   // a track map (model row or Convert::ToVariant keys)
//   ItemMenus.openCard(card, item, x, y)     // a card map (album, single, playlist, artist, song, ...)
// with (x, y) in `item`'s coordinates. The shell's MenuHost registers itself as `host`; with no
// host (QML tests, a skin preview) the calls do nothing and return false. TrackRow and Card call
// these on right-click, the Menu key and their "more" button unless `autoMenu` is false.
QtObject {
    /** The MenuHost that shows the menus (MenuHost registers itself when it completes). */
    property var host: null

    /** Keys a track map may carry; QML model rows are copied into a plain map with these. */
    readonly property var trackKeys: ["videoId", "title", "artists", "artistsText", "albumId", "albumName", "duration",
                                      "durationLabel", "explicit", "thumbnail", "setVideoId", "like", "available"]

    /** A plain JS copy of a track (delegate `model` objects can't cross into C++ as maps). */
    function plainTrack(track) {
        const out = {}
        if (!track)
            return out
        for (const key of trackKeys) {
            if (track[key] !== undefined)
                out[key] = track[key]
        }
        return out
    }

    function openTrack(track, item, x, y, extras) {
        if (!host || !track || !track.videoId)
            return false
        host.openTrack(plainTrack(track), item, x, y, extras || null)
        return true
    }

    function openCard(card, item, x, y) {
        if (!host || !card)
            return false
        host.openCard(card, item, x, y)
        return true
    }

    /** The "Add to playlist" dialog for these video ids (the player bar, Now Playing, skins). */
    function addToPlaylist(videoIds, title) {
        if (!host || !videoIds || videoIds.length === 0)
            return false
        host.openPlaylistPicker(videoIds, title || "")
        return true
    }
}
