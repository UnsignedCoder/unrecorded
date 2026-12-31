package com.unsignedhub.unrecorded

import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.util.Log
import androidx.annotation.OptIn
import androidx.media3.common.AudioAttributes
import androidx.media3.common.C
import androidx.media3.common.ForwardingPlayer
import androidx.media3.common.MediaItem
import androidx.media3.common.MediaMetadata
import androidx.media3.common.PlaybackException
import androidx.media3.common.Player
import androidx.media3.common.SimpleBasePlayer
import androidx.media3.common.util.UnstableApi
import com.google.common.util.concurrent.Futures
import com.google.common.util.concurrent.ListenableFuture
import com.google.common.util.concurrent.SettableFuture

/**
 * The engine as a Media3 Player (ROADMAP 14.3.1, ADR-0330). It plays nothing itself: every command
 * goes to the native PlaybackController and the state is read back from EngineSession's snapshot,
 * so the queue, repeat, shuffle, gapless and the Jam stay the engine's. The timeline is the current
 * song only (the engine owns the queue); Next and Previous are always the engine's own (see [wrap]).
 *
 * Focus: [gate] is asked before any play; it requests audio focus and refuses while another app holds
 * it. [letGo] runs when the user pauses or stops, and gives focus back (AudioFocus, ADR-0332).
 */
@OptIn(UnstableApi::class)
class EnginePlayer(private val gate: () -> Boolean, private val letGo: () -> Unit) : SimpleBasePlayer(Looper.getMainLooper()) {
    @Volatile
    var current = EngineSession.Snapshot()
        private set

    private val onChanged: () -> Unit = { refresh() }
    private val handler = Handler(Looper.getMainLooper())

    /** Commands the engine hasn't reflected yet: done when [Pending.reached] holds, or on timeout. */
    private class Pending(val reached: (EngineSession.Snapshot) -> Boolean, val future: SettableFuture<Unit>)
    private val pending = ArrayList<Pending>()

    init {
        EngineSession.addListener(onChanged)
        refresh()
    }

    /** Reads the engine again and tells Media3 (main thread). */
    fun refresh() {
        current = EngineSession.snapshot()
        settle()
        invalidateState()
    }

    private fun settle() {
        val it = pending.iterator()
        while (it.hasNext()) {
            val p = it.next()
            if (p.reached(current)) {
                it.remove()
                p.future.set(Unit)
            }
        }
    }

    /**
     * The engine applies commands on its own thread, so the snapshot read right after one still shows
     * the old state. SimpleBasePlayer keeps its placeholder state until the returned future is done;
     * this finishes it once the engine shows [reached], re-reading the engine meanwhile (a seek
     * publishes before the decoder has moved), and gives up after [timeoutMs].
     */
    private fun awaitEngine(timeoutMs: Long = 2000, reached: (EngineSession.Snapshot) -> Boolean): ListenableFuture<*> {
        val p = Pending(reached, SettableFuture.create())
        pending.add(p)
        for (delay in longArrayOf(100, 300, 700, 1200)) handler.postDelayed({ if (!p.future.isDone) refresh() }, delay)
        handler.postDelayed({
            if (pending.remove(p)) {
                p.future.set(Unit)
                refresh()
            }
        }, timeoutMs)
        return p.future
    }

    override fun getState(): State {
        val s = current
        val builder = State.Builder()
            .setAvailableCommands(commandsFor(s))
            .setAudioAttributes(AUDIO_ATTRIBUTES)
        if (!s.hasTrack) {
            return builder.setPlaybackState(Player.STATE_IDLE)
                .setPlayWhenReady(false, Player.PLAY_WHEN_READY_CHANGE_REASON_USER_REQUEST)
                .build()
        }
        val playWhenReady = s.status == EngineSession.PLAYING || s.status == EngineSession.CHANGING
        val state = when (s.status) {
            EngineSession.CHANGING -> Player.STATE_BUFFERING
            EngineSession.PLAYING, EngineSession.PAUSED -> Player.STATE_READY
            else -> if (s.error.isEmpty()) Player.STATE_ENDED else Player.STATE_IDLE
        }
        val metadata = MediaMetadata.Builder()
            .setTitle(s.title)
            .setArtist(s.artist)
            .setAlbumTitle(s.album.ifEmpty { null })
            .setArtworkUri(s.artworkUrl.takeIf { it.startsWith("https://") }?.let(Uri::parse))
            .setIsPlayable(true)
            .setIsBrowsable(false)
            .setUserRating(androidx.media3.common.HeartRating(s.liked))
            .build()
        val item = MediaItem.Builder().setMediaId(s.videoId).setMediaMetadata(metadata).build()
        val data = MediaItemData.Builder(s.itemId.ifEmpty { s.videoId })
            .setMediaItem(item)
            .setMediaMetadata(metadata)
            .setDurationUs(if (s.durationMs > 0) s.durationMs * 1000 else C.TIME_UNSET)
            .setIsSeekable(s.canSeek)
            .build()
        val position = if (s.status == EngineSession.PLAYING)
            PositionSupplier.getExtrapolating(s.positionMs, 1f) else PositionSupplier.getConstant(s.positionMs)
        builder.setPlaylist(listOf(data))
            .setCurrentMediaItemIndex(0)
            .setContentPositionMs(position)
            .setPlaybackState(state)
            .setPlayWhenReady(playWhenReady, Player.PLAY_WHEN_READY_CHANGE_REASON_USER_REQUEST)
            .setIsLoading(s.status == EngineSession.CHANGING)
        if (state == Player.STATE_IDLE && s.error.isNotEmpty()) {
            builder.setPlayerError(PlaybackException(s.error, null, PlaybackException.ERROR_CODE_UNSPECIFIED))
        }
        return builder.build()
    }

    override fun handleSetPlayWhenReady(playWhenReady: Boolean): ListenableFuture<*> {
        if (playWhenReady) {
            if (!gate()) {
                Log.i(TAG, "play refused: no audio focus")
                return Futures.immediateVoidFuture()
            }
            EngineSession.play()
            return awaitEngine { it.wantsPlayback }
        }
        EngineSession.pause()
        letGo()
        return awaitEngine { !it.wantsPlayback }
    }

    override fun handlePrepare(): ListenableFuture<*> = Futures.immediateVoidFuture()

    override fun handleStop(): ListenableFuture<*> {
        EngineSession.stop()
        letGo()
        return awaitEngine { !it.wantsPlayback }
    }

    override fun handleRelease(): ListenableFuture<*> {
        EngineSession.removeListener(onChanged)
        handler.removeCallbacksAndMessages(null)
        pending.forEach { it.future.set(Unit) }
        pending.clear()
        return Futures.immediateVoidFuture()
    }

    override fun handleSeek(mediaItemIndex: Int, positionMs: Long, seekCommand: Int): ListenableFuture<*> {
        if (positionMs == C.TIME_UNSET || !current.canSeek) return Futures.immediateVoidFuture()
        val target = positionMs.coerceAtLeast(0)
        EngineSession.seek(target)
        return awaitEngine { kotlin.math.abs(it.positionMs - target) < 1500 }
    }

    /**
     * Playback resumption (ADR-0221, ADR-0333) hands back the item onPlaybackResumption gave Media3,
     * which is the engine's cued song: nothing to change. Any other item is ignored; only trusted
     * controllers have this command at all (PlaybackService.onConnect).
     */
    override fun handleSetMediaItems(mediaItems: MutableList<MediaItem>, startIndex: Int, startPositionMs: Long): ListenableFuture<*> {
        val id = mediaItems.getOrNull(if (startIndex == C.INDEX_UNSET) 0 else startIndex)?.mediaId
        if (id != current.videoId) Log.w(TAG, "setMediaItems ignored: the engine owns the queue")
        return Futures.immediateVoidFuture()
    }

    private fun commandsFor(s: EngineSession.Snapshot): Player.Commands {
        val builder = Player.Commands.Builder().addAll(
            Player.COMMAND_GET_CURRENT_MEDIA_ITEM,
            Player.COMMAND_GET_TIMELINE,
            Player.COMMAND_GET_METADATA,
            Player.COMMAND_GET_AUDIO_ATTRIBUTES,
            Player.COMMAND_RELEASE,
            Player.COMMAND_PREPARE,
            Player.COMMAND_SET_MEDIA_ITEM,
        )
        if (s.hasTrack) {
            builder.addAll(Player.COMMAND_PLAY_PAUSE, Player.COMMAND_STOP,
                Player.COMMAND_SEEK_TO_PREVIOUS, Player.COMMAND_SEEK_TO_PREVIOUS_MEDIA_ITEM,
                Player.COMMAND_SEEK_TO_NEXT, Player.COMMAND_SEEK_TO_NEXT_MEDIA_ITEM)
            if (s.canSeek) builder.add(Player.COMMAND_SEEK_IN_CURRENT_MEDIA_ITEM)
        }
        return builder.build()
    }

    companion object {
        private const val TAG = "ytm.player"

        private val AUDIO_ATTRIBUTES = AudioAttributes.Builder()
            .setUsage(C.USAGE_MEDIA)
            .setContentType(C.AUDIO_CONTENT_TYPE_MUSIC)
            .build()

        /**
         * The player the session gets. The timeline holds one song, so Media3's own Next/Previous
         * would find no item to move to; this sends them to the engine, which knows the queue.
         */
        fun wrap(player: EnginePlayer): Player = object : ForwardingPlayer(player) {
            override fun seekToNext() = EngineSession.next()
            override fun seekToNextMediaItem() = EngineSession.next()
            override fun seekToPrevious() = EngineSession.previous()
            override fun seekToPreviousMediaItem() = EngineSession.previous()
        }
    }
}
