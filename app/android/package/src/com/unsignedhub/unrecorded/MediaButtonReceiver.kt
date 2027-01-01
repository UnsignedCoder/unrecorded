package com.unsignedhub.unrecorded

import android.content.Context
import android.content.Intent
import android.util.Log
import android.view.KeyEvent
import androidx.annotation.OptIn
import androidx.media3.common.util.UnstableApi

/**
 * Media buttons when no session is alive (headset, Bluetooth, the system's resumption; ADR-0333).
 * Media3's receiver starts PlaybackService, whose session asks onPlaybackResumption for the cued song.
 * Exported, so its input is hostile: anything but a media-button intent carrying a known media key
 * is dropped before Media3 sees it, and Media3 gets a clean intent rebuilt from the key code alone.
 */
@OptIn(UnstableApi::class)
class MediaButtonReceiver : androidx.media3.session.MediaButtonReceiver() {
    override fun onReceive(context: Context, intent: Intent?) {
        if (intent?.action != Intent.ACTION_MEDIA_BUTTON) return
        // The typed overload is API 33+; minSdk is 30.
        @Suppress("DEPRECATION")
        val key = intent.getParcelableExtra<KeyEvent>(Intent.EXTRA_KEY_EVENT)
        if (key == null || key.keyCode !in KEYS) {
            Log.w(TAG, "media button dropped (key ${key?.keyCode})")
            return
        }
        Log.i(TAG, "media button ${key.keyCode} action ${key.action}")
        super.onReceive(context, Intent(Intent.ACTION_MEDIA_BUTTON).putExtra(Intent.EXTRA_KEY_EVENT, KeyEvent(key.action, key.keyCode)))
    }

    private companion object {
        const val TAG = "ytm.mediabutton"
        val KEYS = setOf(KeyEvent.KEYCODE_MEDIA_PLAY, KeyEvent.KEYCODE_MEDIA_PAUSE, KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE,
            KeyEvent.KEYCODE_HEADSETHOOK, KeyEvent.KEYCODE_MEDIA_STOP, KeyEvent.KEYCODE_MEDIA_NEXT,
            KeyEvent.KEYCODE_MEDIA_PREVIOUS)
    }
}
