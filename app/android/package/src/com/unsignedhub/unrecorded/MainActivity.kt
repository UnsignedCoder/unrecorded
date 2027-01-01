package com.unsignedhub.unrecorded

import android.content.Intent
import android.content.pm.ApplicationInfo
import android.content.res.Configuration
import android.os.Bundle
import android.os.SystemClock
import android.util.Log
import android.view.KeyEvent
import androidx.core.splashscreen.SplashScreen.Companion.installSplashScreen
import org.qtproject.qt.android.bindings.QtActivity

/**
 * The one Qt activity (docs/PLATFORM_ANDROID.md). It doesn't own the engine: EngineHost does
 * (ADR-0253), so destroying this activity costs the UI only.
 */
class MainActivity : QtActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        // The system splash (ADR-0328) stays until Qt's first frame (hideSplashScreen below), at most
        // SPLASH_MAX_MS. Installed before super.onCreate: it sets the post-splash theme, which also
        // keeps Qt from choosing its own.
        val splashStart = SystemClock.uptimeMillis()
        installSplashScreen().setKeepOnScreenCondition {
            !AndroidUi.splashReleased && SystemClock.uptimeMillis() - splashStart < SPLASH_MAX_MS
        }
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
        AndroidUi.attach(this)
        FallbackPlayer.attach(this)
        handleSpikeIntent(intent)
        LinkIntents.handle(this, intent, savedInstanceState)
        if (savedInstanceState == null) Diagnostics.handleDebugIntent(this, intent)
    }

    override fun onResume() {
        super.onResume()
        AndroidUi.onResume(this) // after Qt's, so the predictive back callback is on top (ADR-0327)
    }

    override fun onPause() {
        AndroidUi.onPause(this)
        super.onPause()
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        AndroidUi.onConfigurationChanged()
    }

    @Deprecated("Activity result API: Qt's activity has no ActivityResultRegistry")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        if (AndroidUi.onActivityResult(this, requestCode, resultCode, data)) return
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
    }

    /** Qt's first frame (main.cpp calls QAndroidApplication::hideSplashScreen): the system splash goes. */
    override fun hideSplashScreen(duration: Int) {
        AndroidUi.releaseSplash()
        super.hideSplashScreen(duration)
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
        AndroidUi.detach(this)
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
        const val SPLASH_MAX_MS = 3000L
        val MEDIA_KEYS = setOf(KeyEvent.KEYCODE_MEDIA_PLAY, KeyEvent.KEYCODE_MEDIA_PAUSE,
            KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE, KeyEvent.KEYCODE_MEDIA_STOP, KeyEvent.KEYCODE_MEDIA_NEXT,
            KeyEvent.KEYCODE_MEDIA_PREVIOUS, KeyEvent.KEYCODE_MEDIA_REWIND, KeyEvent.KEYCODE_MEDIA_FAST_FORWARD,
            KeyEvent.KEYCODE_HEADSETHOOK, KeyEvent.KEYCODE_MUTE)
        const val ACTION_SPIKE_PLAY = "com.unsignedhub.unrecorded.action.SPIKE_PLAY"
    }
}