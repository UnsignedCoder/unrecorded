package com.unsignedhub.unrecorded

import android.content.ComponentName
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.os.Bundle
import android.util.Log
import android.view.KeyEvent
import androidx.annotation.OptIn
import androidx.media3.common.util.UnstableApi
import androidx.media3.session.MediaController
import androidx.media3.session.SessionToken
import com.google.common.util.concurrent.ListenableFuture
import com.google.common.util.concurrent.MoreExecutors
import org.qtproject.qt.android.bindings.QtActivity

/**
 * The one Qt activity (docs/PLATFORM_ANDROID.md). It doesn't own the engine: EngineHost does
 * (ADR-0253), so destroying this activity costs the UI only. Playback it starts goes through a
 * MediaController to PlaybackService, which is how the service starts from a foreground action
 * (ROADMAP 14.3.2).
 */
@OptIn(UnstableApi::class)
class MainActivity : QtActivity() {
    private var controller: ListenableFuture<MediaController>? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        EngineHost.initialise(this)
        EngineHost.attach("activity")
        val before = EngineHost.status()
        Log.i(TAG, "onCreate: $before")
        val run = Regex("mainEntries=(\\d+) mainExits=(\\d+) engine=\\w+ playing=(\\w+)").find(before)
        if (run != null && QtLifetime.restartIfQtStopped(this, run.groupValues[1].toInt(),
                run.groupValues[2].toInt(), run.groupValues[3] == "on")) {
            super.onCreate(savedInstanceState)
            return
        }
        super.onCreate(savedInstanceState)
        handleIntent(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        handleIntent(intent)
    }

    /**
     * Media keys go to the media session, not to Qt: Qt's dispatchKeyEvent consumes them, so with the
     * app in front a headset's play/pause would never reach PlaybackService. Returning false lets the
     * window's fallback handler pass them to the system's session dispatch.
     */
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.keyCode in MEDIA_KEYS) return false
        return super.dispatchKeyEvent(event)
    }

    override fun onDestroy() {
        controller?.let(MediaController::releaseFuture)
        controller = null
        var keep = !isChangingConfigurations
        Log.i(TAG, "onDestroy (finishing=$isFinishing, keepProcess=$keep): ${EngineHost.status()}")
        if (keep) keep = QtLifetime.retainQt(this)
        super.onDestroy()
        if (keep) QtLifetime.terminateQt(this)
    }

    /**
     * After a Qt restart (RestartActivity), playback that was running resumes. Debug builds also take
     * `am start -n <pkg>/.MainActivity -a <pkg>.action.DEBUG_PLAY` (play the cued song) and
     * `-a <pkg>.action.DEBUG_FIXTURES` (switch to the offline test tracks and play them, ADR-0334), and
     * `-a <pkg>.action.DEBUG_JAM --es server ws://127.0.0.1:<port> --es token <join token>` (fixture
     * mode, then join a test Jam server through adb reverse as a guest; ROADMAP 14.3.6, ADR-0336).
     */
    private fun handleIntent(intent: Intent?) {
        if (intent == null) return
        val debug = applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0
        when {
            intent.getBooleanExtra(QtLifetime.EXTRA_RESUME, false) -> withController { it.play() }
            debug && intent.action == ACTION_DEBUG_PLAY -> withController { it.play() }
            debug && intent.action == ACTION_DEBUG_FIXTURES && EngineSession.fixturesAvailable() -> Thread({
                // Seeding encodes three tones with the platform encoder: off the main thread.
                val ok = EngineSession.enableFixtures()
                Log.i(TAG, "fixtures ${if (ok) "on" else "unavailable (the engine already runs in normal mode?)"}")
                if (ok) runOnUiThread { withController { it.sendCustomCommand(PlaybackService.PLAY_FIXTURES, Bundle.EMPTY) } }
            }, "ytm-fixtures").start()
            debug && intent.action == ACTION_DEBUG_JAM && EngineSession.fixturesAvailable() -> {
                val server = intent.getStringExtra("server").orEmpty()
                val token = intent.getStringExtra("token").orEmpty()
                Thread({
                    val ok = EngineSession.enableFixtures()
                    // Bind the session first, so the service is there when the room starts playing.
                    if (ok) runOnUiThread { withController { Thread({ Log.i(TAG, "jam join ${EngineSession.jamJoin(server, token)}") }, "ytm-jam").start() } }
                }, "ytm-fixtures").start()
            }
            debug && intent.action == ACTION_DEBUG_JAM_LEAVE -> EngineSession.jamLeave()
        }
    }

    private fun withController(action: (MediaController) -> Unit) {
        val future = controller ?: MediaController.Builder(this, SessionToken(this, ComponentName(this, PlaybackService::class.java)))
            .buildAsync().also { controller = it }
        future.addListener({
            try {
                action(future.get())
            } catch (e: Exception) {
                Log.e(TAG, "no media session", e)
            }
        }, MoreExecutors.directExecutor())
    }

    private companion object {
        const val TAG = "ytm.main"
        val MEDIA_KEYS = setOf(KeyEvent.KEYCODE_MEDIA_PLAY, KeyEvent.KEYCODE_MEDIA_PAUSE,
            KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE, KeyEvent.KEYCODE_MEDIA_STOP, KeyEvent.KEYCODE_MEDIA_NEXT,
            KeyEvent.KEYCODE_MEDIA_PREVIOUS, KeyEvent.KEYCODE_MEDIA_REWIND, KeyEvent.KEYCODE_MEDIA_FAST_FORWARD,
            KeyEvent.KEYCODE_HEADSETHOOK, KeyEvent.KEYCODE_MUTE)
        const val ACTION_DEBUG_PLAY = "com.unsignedhub.unrecorded.action.DEBUG_PLAY"
        const val ACTION_DEBUG_FIXTURES = "com.unsignedhub.unrecorded.action.DEBUG_FIXTURES"
        const val ACTION_DEBUG_JAM = "com.unsignedhub.unrecorded.action.DEBUG_JAM"
        const val ACTION_DEBUG_JAM_LEAVE = "com.unsignedhub.unrecorded.action.DEBUG_JAM_LEAVE"
    }
}
