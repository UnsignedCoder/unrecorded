package com.unsignedhub.unrecorded

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.os.Handler
import android.os.Looper
import android.util.Log

/**
 * Audio focus for the engine (ROADMAP 14.3.3, ADR-0332). The engine's AAudio output doesn't take
 * focus, so this does, as a music player should:
 *  - [request] before every play; a refusal (a call is ringing) means no play;
 *  - permanent loss pauses and gives focus back; a transient loss pauses and resumes on regain;
 *  - "can duck" lowers the engine's gain ([DUCK_GAIN], through PlaybackController::SetDuckGain)
 *    instead of the system ducking us, so the fade is ours and a Jam keeps its clock;
 *  - [abandon] when the user pauses or stops.
 * Main thread only.
 */
class AudioFocus(context: Context, private val onPause: () -> Unit, private val onResume: () -> Unit) {
    private val manager = context.getSystemService(AudioManager::class.java)
    private val handler = Handler(Looper.getMainLooper())
    private var held = false
    private var resumeOnGain = false

    private val request: AudioFocusRequest = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
        .setAudioAttributes(AudioAttributes.Builder()
            .setUsage(AudioAttributes.USAGE_MEDIA)
            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
            .build())
        // We duck ourselves: with this set, the system sends CAN_DUCK instead of lowering our stream.
        .setWillPauseWhenDucked(true)
        .setAcceptsDelayedFocusGain(false)
        .setOnAudioFocusChangeListener(::onChange, handler)
        .build()

    /** Takes focus for a play. False if the system refused (the play must not start). */
    fun request(): Boolean {
        if (held) return true
        val result = manager.requestAudioFocus(request)
        held = result == AudioManager.AUDIOFOCUS_REQUEST_GRANTED
        resumeOnGain = false
        Log.i(TAG, "request: ${if (held) "granted" else "refused ($result)"}")
        if (held) EngineSession.setDuckGain(1f)
        return held
    }

    /** Gives focus back (the user paused or stopped). */
    fun abandon() {
        resumeOnGain = false
        if (!held) return
        manager.abandonAudioFocusRequest(request)
        held = false
        EngineSession.setDuckGain(1f)
        Log.i(TAG, "abandoned")
    }

    val isHeld: Boolean get() = held

    private fun onChange(change: Int) {
        Log.i(TAG, "focus change $change")
        when (change) {
            AudioManager.AUDIOFOCUS_GAIN -> {
                EngineSession.setDuckGain(1f)
                if (resumeOnGain) {
                    resumeOnGain = false
                    onResume()
                }
            }
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK -> EngineSession.setDuckGain(DUCK_GAIN)
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT -> {
                // Resume on regain only if we were the ones playing.
                resumeOnGain = EngineSession.snapshot().wantsPlayback
                onPause()
            }
            AudioManager.AUDIOFOCUS_LOSS -> {
                resumeOnGain = false
                onPause()
                manager.abandonAudioFocusRequest(request)
                held = false
                EngineSession.setDuckGain(1f)
            }
        }
    }

    companion object {
        private const val TAG = "ytm.focus"
        /** Amplitude while ducked (about -14 dB). */
        const val DUCK_GAIN = 0.2f
    }
}
