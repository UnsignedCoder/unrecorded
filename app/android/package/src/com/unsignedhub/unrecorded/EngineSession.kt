package com.unsignedhub.unrecorded

import android.content.Context
import android.os.Handler
import android.os.Looper
import java.util.concurrent.CopyOnWriteArraySet
import java.util.concurrent.atomic.AtomicBoolean
import org.json.JSONObject

/**
 * The engine's playback as the media session sees it (ROADMAP 14.3, ADR-0330): commands go to the
 * native PlaybackController (PlaybackJni.cpp); state comes back as one JSON snapshot built from the
 * engine's PlaybackSessionState. The engine calls [onNativeChanged] from its own threads when
 * something the session shows changed; listeners hear about it on the main thread.
 */
object EngineSession {
    /** Same values as PlaybackSessionState::Status (and the desktop's MediaSessionState). */
    const val CLOSED = 0
    const val CHANGING = 1
    const val STOPPED = 2
    const val PLAYING = 3
    const val PAUSED = 4

    /** The artwork size the session asks the thumbnail cache for (PlaybackFixtures.cpp seeds this size). */
    const val ARTWORK_PX = 512

    /** One reading of the engine. Text fields are untrusted data from YouTube: shown as text only. */
    data class Snapshot(
        val engine: Boolean = false,
        val fixtures: Boolean = false,
        val status: Int = CLOSED,
        val title: String = "",
        val artist: String = "",
        val album: String = "",
        val artworkUrl: String = "",
        val videoId: String = "",
        val itemId: String = "",
        val positionMs: Long = 0,
        val durationMs: Long = 0,
        val liked: Boolean = false,
        val canLike: Boolean = false,
        val hasNext: Boolean = false,
        val error: String = "",
        val playing: Boolean = false,
        val wantsPlayback: Boolean = false,
        val canSeek: Boolean = false,
        val duckGain: Float = 1f,
    ) {
        val hasTrack: Boolean get() = status != CLOSED

        companion object {
            fun parse(text: String): Snapshot {
                val o = JSONObject(text)
                return Snapshot(
                    engine = o.optBoolean("engine"),
                    fixtures = o.optBoolean("fixtures"),
                    status = o.optInt("status", CLOSED),
                    title = o.optString("title"),
                    artist = o.optString("artist"),
                    album = o.optString("album"),
                    artworkUrl = o.optString("artworkUrl"),
                    videoId = o.optString("videoId"),
                    itemId = o.optString("itemId"),
                    positionMs = o.optLong("positionMs"),
                    durationMs = o.optLong("durationMs"),
                    liked = o.optBoolean("liked"),
                    canLike = o.optBoolean("canLike"),
                    hasNext = o.optBoolean("hasNext"),
                    error = o.optString("error"),
                    playing = o.optBoolean("playing"),
                    wantsPlayback = o.optBoolean("wantsPlayback"),
                    canSeek = o.optBoolean("canSeek"),
                    duckGain = o.optDouble("duckGain", 1.0).toFloat(),
                )
            }
        }
    }

    private val main = Handler(Looper.getMainLooper())
    private val listeners = CopyOnWriteArraySet<() -> Unit>()
    private val changePending = AtomicBoolean(false)

    /** Called on the main thread when a play needs the service in the foreground (ADR-0331). */
    @Volatile
    var foregroundWanted: (() -> Unit)? = null

    /** Creates the engine (if it isn't yet) and starts listening to it. False if it couldn't be created. */
    fun start(context: Context): Boolean {
        EngineHost.initialise(context)
        return nativeStart()
    }

    fun snapshot(): Snapshot = Snapshot.parse(nativeSnapshot())

    fun addListener(listener: () -> Unit) = listeners.add(listener)
    fun removeListener(listener: () -> Unit) = listeners.remove(listener)

    /** Plays: resumes a paused or cued song, or plays the queue's current item. */
    fun play() = nativePlay()
    fun pause() = nativePause()
    fun next() = nativeNext()
    fun previous() = nativePrevious()
    fun seek(positionMs: Long) = nativeSeek(positionMs)
    fun stop() = nativeStop()
    /** Toggles the current track's like (optimistic; reverted if YouTube refuses). Returns the new state. */
    fun toggleLike(): Boolean = nativeToggleLike()
    /** Audio-focus ducking through the engine's gain (ADR-0332): 1 = none. */
    fun setDuckGain(gain: Float) = nativeSetDuckGain(gain)
    /** Artwork bytes from the engine's ThumbnailCache (allowlisted hosts only); blocks up to 15 s. Never on the main thread. */
    fun thumbnail(url: String, sizePx: Int): ByteArray? = nativeThumbnail(url, sizePx)
    /** PlaybackService reports its foreground state: the output gate (ADR-0331). */
    fun setForeground(foreground: Boolean) = nativeSetForeground(foreground)

    /** Debug builds only (ADR-0334). */
    fun fixturesAvailable(): Boolean = nativeFixturesAvailable()
    fun enableFixtures(): Boolean = nativeEnableFixtures()
    fun playFixtures(): Boolean = nativePlayFixtures()

    /** Debug, fixture mode only: join a Jam on a loopback test server (ROADMAP 14.3.6, ADR-0336). */
    fun jamJoin(server: String, token: String): Boolean = nativeJamJoin(server, token)
    fun jamLeave() = nativeJamLeave()

    /** Up-call from an engine thread: coalesced into one main-thread notification. */
    @JvmStatic
    fun onNativeChanged() {
        if (!changePending.compareAndSet(false, true)) return
        main.post {
            changePending.set(false)
            for (listener in listeners) listener()
        }
    }

    /** Up-call from the player thread, which is waiting for the output gate. */
    @JvmStatic
    fun onForegroundWanted() {
        main.post { foregroundWanted?.invoke() }
    }

    @JvmStatic private external fun nativeStart(): Boolean
    @JvmStatic private external fun nativeSnapshot(): String
    @JvmStatic private external fun nativePlay()
    @JvmStatic private external fun nativePause()
    @JvmStatic private external fun nativeNext()
    @JvmStatic private external fun nativePrevious()
    @JvmStatic private external fun nativeSeek(positionMs: Long)
    @JvmStatic private external fun nativeStop()
    @JvmStatic private external fun nativeToggleLike(): Boolean
    @JvmStatic private external fun nativeSetDuckGain(gain: Float)
    @JvmStatic private external fun nativeThumbnail(url: String, sizePx: Int): ByteArray?
    @JvmStatic private external fun nativeSetForeground(foreground: Boolean)
    @JvmStatic private external fun nativeFixturesAvailable(): Boolean
    @JvmStatic private external fun nativeEnableFixtures(): Boolean
    @JvmStatic private external fun nativePlayFixtures(): Boolean
    @JvmStatic private external fun nativeJamJoin(server: String, token: String): Boolean
    @JvmStatic private external fun nativeJamLeave()
}
