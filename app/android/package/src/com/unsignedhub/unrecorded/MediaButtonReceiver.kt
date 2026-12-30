package com.unsignedhub.unrecorded

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.util.Log
import android.view.KeyEvent

/**
 * Media buttons when no session is alive (headset, Bluetooth, the system's resumption). Exported, so its
 * input is hostile: only the KeyEvent's key code is read, and the only effect is a playback command to
 * our own service (no component or URI from the intent is ever used).
 */
class MediaButtonReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        if (intent.action != Intent.ACTION_MEDIA_BUTTON) return
        // The typed overload is API 33+; minSdk is 30.
        @Suppress("DEPRECATION")
        val key = intent.getParcelableExtra<KeyEvent>(Intent.EXTRA_KEY_EVENT)
        if (key == null) {
            Log.w(TAG, "media button without a key event")
            return
        }
        if (key.action != KeyEvent.ACTION_DOWN) return
        val command = when (key.keyCode) {
            KeyEvent.KEYCODE_MEDIA_PLAY -> PlaybackService.ACTION_PLAY
            KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE, KeyEvent.KEYCODE_HEADSETHOOK -> PlaybackService.ACTION_TOGGLE
            KeyEvent.KEYCODE_MEDIA_PAUSE -> PlaybackService.ACTION_PAUSE
            KeyEvent.KEYCODE_MEDIA_STOP -> PlaybackService.ACTION_STOP
            else -> return
        }
        Log.i(TAG, "media button ${key.keyCode} -> $command")
        PlaybackService.send(context, command)
    }

    private companion object {
        const val TAG = "ytm.mediabutton"
    }
}