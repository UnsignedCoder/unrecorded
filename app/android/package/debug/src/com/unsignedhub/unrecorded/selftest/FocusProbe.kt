package com.unsignedhub.unrecorded.selftest

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.util.Log

/**
 * Debug builds only (ROADMAP 14.3.3, ADR-0332): "another app" taking audio focus on an emulator,
 * where no other media app is installed. Runs in its own `:focusprobe` process, so AudioService sees
 * a separate client, as it would a second app. Driven by tools/android/playback-check.ps1:
 * `am broadcast -n com.unsignedhub.unrecorded/.selftest.FocusProbe --es take gain|transient|duck|release`.
 * Reads one string extra and nothing else.
 */
class FocusProbe : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val manager = context.getSystemService(AudioManager::class.java)
        held?.let {
            manager.abandonAudioFocusRequest(it)
            held = null
        }
        val gain = when (intent.getStringExtra("take")) {
            "gain" -> AudioManager.AUDIOFOCUS_GAIN
            "transient" -> AudioManager.AUDIOFOCUS_GAIN_TRANSIENT
            "duck" -> AudioManager.AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK
            else -> {
                Log.i(TAG, "released")
                return
            }
        }
        val request = AudioFocusRequest.Builder(gain)
            .setAudioAttributes(AudioAttributes.Builder()
                .setUsage(if (gain == AudioManager.AUDIOFOCUS_GAIN) AudioAttributes.USAGE_MEDIA else AudioAttributes.USAGE_ASSISTANCE_NAVIGATION_GUIDANCE)
                .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                .build())
            .setOnAudioFocusChangeListener { change -> Log.i(TAG, "probe focus change $change") }
            .build()
        val result = manager.requestAudioFocus(request)
        if (result == AudioManager.AUDIOFOCUS_REQUEST_GRANTED) held = request
        Log.i(TAG, "took $gain: result $result")
    }

    private companion object {
        const val TAG = "ytm.focusprobe"
        /** Held across broadcasts while this process lives. */
        var held: AudioFocusRequest? = null
    }
}
