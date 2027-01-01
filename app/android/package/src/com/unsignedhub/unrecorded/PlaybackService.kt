package com.unsignedhub.unrecorded

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.media.AudioManager
import android.net.wifi.WifiManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.util.Log
import androidx.annotation.OptIn
import androidx.media3.common.Player
import androidx.media3.common.util.UnstableApi
import androidx.media3.session.CommandButton
import androidx.media3.session.MediaSession
import androidx.media3.session.MediaSessionService
import androidx.media3.session.SessionCommand
import androidx.media3.session.SessionCommands
import androidx.media3.session.SessionError
import androidx.media3.session.SessionResult
import com.google.common.util.concurrent.Futures
import com.google.common.util.concurrent.ListenableFuture

/**
 * The media service (ROADMAP 14.3, ADR-0254, ADR-0330): a Media3 MediaSessionService over
 * [EnginePlayer]. Media3 owns the notification (Previous / Play-Pause / Next in the compact view,
 * Like and Close as custom commands) and the foreground state; this class adds what an engine that
 * plays through its own AAudio stream needs:
 *  - the output gate (ADR-0331): the engine opens its stream only once this service is in the
 *    foreground, so the service reports every foreground change to EngineSession;
 *  - audio focus and becoming-noisy (ADR-0332);
 *  - a partial wake lock and a Wi-Fi lock held only while the engine plays or loads (ADR-0335);
 *  - the controller allowlist and playback resumption (ADR-0333).
 */
@OptIn(UnstableApi::class)
class PlaybackService : MediaSessionService() {
    private val handler = Handler(Looper.getMainLooper())
    private var session: MediaSession? = null
    private lateinit var player: EnginePlayer
    private lateinit var focus: AudioFocus
    private lateinit var locks: PlaybackLocks
    private var noisyRegistered = false
    private var shownLike: Pair<Boolean, Boolean>? = null
    private var lastForeground: Boolean? = null
    private val onChanged: () -> Unit = { onEngineChanged() }

    /** Headphones unplugged or a Bluetooth sink gone: pause, as every player does. */
    private val noisy = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (intent.action != AudioManager.ACTION_AUDIO_BECOMING_NOISY) return
            Log.i(TAG, "becoming noisy: pausing")
            EngineSession.pause()
            focus.abandon()
        }
    }

    override fun onCreate() {
        super.onCreate()
        EngineHost.initialise(this)
        EngineHost.attach("service")
        if (!EngineSession.start(this)) Log.e(TAG, "the engine could not be created: ${EngineHost.status()}")
        focus = AudioFocus(this, onPause = { EngineSession.pause() }, onResume = { EngineSession.play() })
        locks = PlaybackLocks(this)
        player = EnginePlayer(gate = { focus.request() }, letGo = { focus.abandon() })
        val snapshot = player.current
        session = MediaSession.Builder(this, EnginePlayer.wrap(player))
            .setId(SESSION_ID)
            .setCallback(Callback())
            .setBitmapLoader(ThumbnailBitmapLoader())
            .setSessionActivity(PendingIntent.getActivity(this, 0,
                Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT))
            .setMediaButtonPreferences(buttons(snapshot))
            .build()
            // Media3 adds a session to the service (and so posts its notification and starts the
            // foreground) only when a controller connects through onGetSession. After a restart of
            // the service with no controller (the system restarting it, or a media button reaching
            // the session from the platform), nothing would: add it now.
            .also { addSession(it) }
        shownLike = snapshot.liked to snapshot.canLike
        // ROADMAP 14.3.5: paused for 10 minutes, the service leaves the foreground (and may then stop).
        setForegroundServiceTimeoutMs(FOREGROUND_TIMEOUT_MS)
        EngineSession.addListener(onChanged)
        EngineSession.foregroundWanted = { onForegroundWanted() }
        reportForeground()
        Log.i(TAG, "onCreate: ${EngineHost.status()}")
    }

    override fun onGetSession(controllerInfo: MediaSession.ControllerInfo): MediaSession? = session

    override fun onUpdateNotification(session: MediaSession, startInForegroundRequired: Boolean) {
        super.onUpdateNotification(session, startInForegroundRequired)
        // Media3 may start or stop the foreground here, or a moment later (artwork); check both.
        reportForeground()
        handler.postDelayed(::reportForeground, 250)
        handler.postDelayed(::reportForeground, 1000)
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        Log.i(TAG, "onTaskRemoved (ongoing=$isPlaybackOngoing): ${EngineHost.status()}")
        super.onTaskRemoved(rootIntent)
    }

    override fun onDestroy() {
        Log.i(TAG, "onDestroy: ${EngineHost.status()}")
        handler.removeCallbacksAndMessages(null)
        EngineSession.removeListener(onChanged)
        EngineSession.foregroundWanted = null
        EngineSession.setForeground(false)
        setNoisyReceiver(false)
        locks.hold(false)
        focus.abandon()
        session?.release()
        session = null
        player.release()
        super.onDestroy()
    }

    /** Keeps the locks, the noisy receiver, focus and the Like button in step with the engine. */
    private fun onEngineChanged() {
        val s = EngineSession.snapshot()
        locks.hold(s.wantsPlayback)
        setNoisyReceiver(s.wantsPlayback)
        // A play that didn't come through the session (the Qt UI, a Jam) still takes focus.
        if (s.wantsPlayback && !focus.isHeld && !focus.request()) {
            Log.i(TAG, "focus refused: pausing")
            EngineSession.pause()
        }
        val like = s.liked to s.canLike
        if (like != shownLike) {
            shownLike = like
            session?.setMediaButtonPreferences(buttons(s))
        }
        reportForeground()
    }

    /** The player thread waits for the output gate: make sure Media3 has looked at the new state. */
    private fun onForegroundWanted() {
        Log.i(TAG, "the engine wants the foreground: ${EngineHost.status()}")
        player.refresh()
        triggerNotificationUpdate()
        handler.postDelayed(::reportForeground, 250)
    }

    private fun reportForeground() {
        val foreground = foregroundServiceType != 0
        if (foreground != lastForeground) {
            lastForeground = foreground
            Log.i(TAG, "foreground=$foreground")
        }
        EngineSession.setForeground(foreground)
    }

    private fun setNoisyReceiver(on: Boolean) {
        if (on == noisyRegistered) return
        if (on) {
            // A protected system broadcast; not exported to other apps.
            registerReceiver(noisy, IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY), Context.RECEIVER_NOT_EXPORTED)
        } else {
            unregisterReceiver(noisy)
        }
        noisyRegistered = on
    }

    private fun buttons(s: EngineSession.Snapshot): List<CommandButton> = listOf(
        CommandButton.Builder(if (s.liked) CommandButton.ICON_HEART_FILLED else CommandButton.ICON_HEART_UNFILLED)
            .setDisplayName(if (s.liked) "Unlike" else "Like")
            .setSessionCommand(LIKE)
            .setSlots(CommandButton.SLOT_OVERFLOW)
            .setEnabled(s.canLike)
            .build(),
        CommandButton.Builder(CommandButton.ICON_STOP)
            .setDisplayName("Close")
            .setSessionCommand(CLOSE)
            .setSlots(CommandButton.SLOT_OVERFLOW)
            .build(),
    )

    private inner class Callback : MediaSession.Callback {
        /**
         * The allowlist (docs/PLATFORM_ANDROID.md "Media controllers", ADR-0333): our own package,
         * Media3's notification controller, Android Auto, and callers the system calls trusted
         * (system UI, Bluetooth, the system's resumption) get every command. Anyone else may read
         * what is playing and nothing more.
         */
        override fun onConnect(session: MediaSession, controller: MediaSession.ControllerInfo): MediaSession.ConnectionResult {
            val own = controller.packageName == packageName
            val trusted = own || controller.isTrusted || session.isMediaNotificationController(controller) ||
                session.isAutoCompanionController(controller) || session.isAutomotiveController(controller)
            Log.i(TAG, "onConnect ${controller.packageName} uid=${controller.uid} trusted=$trusted")
            if (!trusted) {
                return MediaSession.ConnectionResult.AcceptedResultBuilder(session, controller)
                    .setAvailableSessionCommands(SessionCommands.EMPTY)
                    .setAvailablePlayerCommands(READ_ONLY)
                    .build()
            }
            val commands = SessionCommands.Builder().add(LIKE).add(CLOSE)
            if (own && EngineSession.fixturesAvailable()) commands.add(PLAY_FIXTURES)
            return MediaSession.ConnectionResult.AcceptedResultBuilder(session, controller)
                .setAvailableSessionCommands(commands.build())
                .build()
        }

        override fun onCustomCommand(session: MediaSession, controller: MediaSession.ControllerInfo,
                                     customCommand: SessionCommand, args: Bundle): ListenableFuture<SessionResult> {
            Log.i(TAG, "command ${customCommand.customAction} from ${controller.packageName}")
            when (customCommand.customAction) {
                LIKE.customAction -> EngineSession.toggleLike()
                CLOSE.customAction -> {
                    EngineSession.stop()
                    focus.abandon()
                    pauseAllPlayersAndStopSelf()
                }
                PLAY_FIXTURES.customAction -> {
                    // Debug builds only, our own package only (onConnect); MainActivity enabled them.
                    if (!focus.request() || !EngineSession.playFixtures())
                        return Futures.immediateFuture(SessionResult(SessionError.ERROR_NOT_SUPPORTED))
                }
                else -> return Futures.immediateFuture(SessionResult(SessionError.ERROR_NOT_SUPPORTED))
            }
            return Futures.immediateFuture(SessionResult(SessionResult.RESULT_SUCCESS))
        }

        /**
         * A media button or the system's resumption with no session alive (ADR-0221): the engine
         * cued the last song when it started, so that is what resumes, from where it stopped.
         */
        override fun onPlaybackResumption(mediaSession: MediaSession, controller: MediaSession.ControllerInfo,
                                          isForPlayback: Boolean): ListenableFuture<MediaSession.MediaItemsWithStartPosition> {
            player.refresh()
            val item = player.currentMediaItem
            val s = player.current
            Log.i(TAG, "playback resumption from ${controller.packageName} (forPlayback=$isForPlayback): ${s.videoId.ifEmpty { "nothing cued" }}")
            if (item == null || !s.hasTrack)
                return Futures.immediateFailedFuture(UnsupportedOperationException("nothing to resume"))
            return Futures.immediateFuture(MediaSession.MediaItemsWithStartPosition(listOf(item), 0, s.positionMs))
        }
    }

    companion object {
        private const val TAG = "ytm.playback"
        private const val SESSION_ID = "unrecorded"
        const val FOREGROUND_TIMEOUT_MS = 10 * 60 * 1000L

        val LIKE = SessionCommand("com.unsignedhub.unrecorded.session.LIKE", Bundle.EMPTY)
        val CLOSE = SessionCommand("com.unsignedhub.unrecorded.session.CLOSE", Bundle.EMPTY)
        val PLAY_FIXTURES = SessionCommand("com.unsignedhub.unrecorded.session.PLAY_FIXTURES", Bundle.EMPTY)

        private val READ_ONLY = Player.Commands.Builder().addAll(
            Player.COMMAND_GET_CURRENT_MEDIA_ITEM,
            Player.COMMAND_GET_TIMELINE,
            Player.COMMAND_GET_METADATA,
            Player.COMMAND_GET_AUDIO_ATTRIBUTES,
        ).build()
    }
}

/**
 * ROADMAP 14.3.5 (ADR-0335): a partial wake lock and a Wi-Fi lock, held only while the engine plays
 * or loads, so a screen-off stream keeps its CPU and its radio, and a paused app holds nothing.
 */
class PlaybackLocks(context: Context) {
    private val wake = context.getSystemService(PowerManager::class.java)
        .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "unrecorded:playback").apply { setReferenceCounted(false) }

    // HIGH_PERF, as Media3's own WifiLockManager uses: LOW_LATENCY works only with the screen on.
    @Suppress("DEPRECATION")
    private val wifi = context.applicationContext.getSystemService(WifiManager::class.java)
        ?.createWifiLock(WifiManager.WIFI_MODE_FULL_HIGH_PERF, "unrecorded:playback")?.apply { setReferenceCounted(false) }

    private var held = false

    @Suppress("WakelockTimeout") // released as soon as playback stops; a timeout would cut a long session
    fun hold(on: Boolean) {
        if (on == held) return
        held = on
        if (on) {
            wake.acquire()
            wifi?.acquire()
        } else {
            if (wake.isHeld) wake.release()
            if (wifi?.isHeld == true) wifi.release()
        }
        Log.i("ytm.locks", if (on) "wake and Wi-Fi locks held" else "wake and Wi-Fi locks released")
    }
}
