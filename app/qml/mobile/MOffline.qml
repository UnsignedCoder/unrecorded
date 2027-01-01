pragma Singleton
import QtQuick
import YtmDesktop

// Offline mode of the phone UI (14.7.3, ADR-0358): one place that knows whether there is a
// connection and what still plays without one. Song rows ask playable(); the shell's banner and
// the Library read `active`. The preview and the tests set `active` and `kept` themselves.
QtObject {
    /** No connection. */
    property bool active: !EngineBridge.online
    /** Does this song play without a connection (downloaded, or still in the cache)? */
    property var kept: videoId => EngineBridge.isPlayable(videoId)

    /** True if the song can play now. Bindings follow the connection and the downloads. */
    function playable(videoId) {
        return !active || (Actions.downloadsRevision >= 0 && kept(videoId))
    }
    /** What a tap on a dimmed row says. */
    function explain() { EngineBridge.showToast(qsTr("Not available offline")) }
}
