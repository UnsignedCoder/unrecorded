package com.unsignedhub.unrecorded

import android.content.Intent
import android.content.pm.ApplicationInfo
import android.os.Bundle
import android.util.Log
import android.view.KeyEvent
import org.qtproject.qt.android.bindings.QtActivity

/**
 * The one Qt activity (docs/PLATFORM_ANDROID.md). It doesn't own the engine: EngineHost does
 * (ADR-0253), so destroying this activity costs the UI only.
 */
class MainActivity : QtActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        EngineHost.initialise(this)
        EngineHost.attach("activity")
        Log.i(TAG, "onCreate: ${EngineHost.status()}")
        val before = EngineHost.status()
        if (Spike.keepProcess(this)) {
            val run = Regex("mainEntries=(\\d+) mainExits=(\\d+) tone=(\\w+)").find(before)
            if (run != null && Spike.restartIfQtStopped(this, run.groupValues[1].toInt(),
                    run.groupValues[2].toInt(), run.groupValues[3] == "on")) {
                super.onCreate(savedInstanceState)
                return
            }
        }
        super.onCreate(savedInstanceState)
        FallbackPlayer.attach(this)
        handleSpikeIntent(intent)
        LinkIntents.handle(this, intent, savedInstanceState)
        if (savedInstanceState == null) Diagnostics.handleDebugIntent(this, intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        handleSpikeIntent(intent)
        LinkIntents.handle(this, intent, null)
        Diagnostics.handleDebugIntent(this, intent)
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

    /** The fallback player plays only while the app is visible (ADR-0258, ADR-0349). */
    override fun onStart() {
        super.onStart()
        FallbackPlayer.setVisible(this, true)
    }

    override fun onStop() {
        FallbackPlayer.setVisible(this, false)
        super.onStop()
    }

    override fun onDestroy() {
        var keep = !isChangingConfigurations && Spike.keepProcess(this)
        Log.i(TAG, "onDestroy (finishing=$isFinishing, keepProcess=$keep): ${EngineHost.status()}")
        FallbackPlayer.detach(this)
        if (keep) keep = Spike.retainQt(this)
        super.onDestroy()
        if (keep) Spike.terminateQt(this)
    }

    /** Debug builds only: `am start -n <pkg>/.MainActivity -a <pkg>.action.SPIKE_PLAY` starts the tone. */
    private fun handleSpikeIntent(intent: Intent?) {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE == 0) return
        if (intent?.action == ACTION_SPIKE_PLAY || intent?.getBooleanExtra(Spike.EXTRA_RESUME, false) == true)
            PlaybackService.send(this, PlaybackService.ACTION_PLAY)
    }

    private companion object {
        const val TAG = "ytm.main"
        val MEDIA_KEYS = setOf(KeyEvent.KEYCODE_MEDIA_PLAY, KeyEvent.KEYCODE_MEDIA_PAUSE,
            KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE, KeyEvent.KEYCODE_MEDIA_STOP, KeyEvent.KEYCODE_MEDIA_NEXT,
            KeyEvent.KEYCODE_MEDIA_PREVIOUS, KeyEvent.KEYCODE_MEDIA_REWIND, KeyEvent.KEYCODE_MEDIA_FAST_FORWARD,
            KeyEvent.KEYCODE_HEADSETHOOK, KeyEvent.KEYCODE_MUTE)
        const val ACTION_SPIKE_PLAY = "com.unsignedhub.unrecorded.action.SPIKE_PLAY"
    }
}