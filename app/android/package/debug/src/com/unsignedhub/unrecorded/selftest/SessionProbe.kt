package com.unsignedhub.unrecorded.selftest

import android.app.Activity
import android.app.Instrumentation
import android.content.ComponentName
import android.os.Bundle
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import androidx.annotation.OptIn
import androidx.media3.common.Player
import androidx.media3.common.util.UnstableApi
import androidx.media3.session.MediaController
import androidx.media3.session.SessionToken
import com.unsignedhub.unrecorded.EngineSession
import com.unsignedhub.unrecorded.PlaybackService
import java.util.concurrent.TimeUnit

/**
 * Debug builds only (ROADMAP 14.3.4, ADR-0333): a test MediaController driving the session the way
 * a car or a Bluetooth remote does (AVRCP-style: play, pause, seek, next, previous, and the Like
 * command), each checked against what the session then reports. A plain Instrumentation, like
 * HostSelfTest, so no test library is added. Fixture playback must already be running
 * (tools/android/playback-check.ps1 starts it):
 * `am instrument -w com.unsignedhub.unrecorded/.selftest.SessionProbe`.
 */
@OptIn(UnstableApi::class)
class SessionProbe : Instrumentation() {
    private val report = StringBuilder()
    private var ok = true

    override fun onCreate(arguments: Bundle?) {
        super.onCreate(arguments)
        start()
    }

    override fun onStart() {
        super.onStart()
        try {
            run()
        } catch (e: Throwable) {
            check("probe ran without throwing (${e.javaClass.simpleName}: ${e.message})", false)
        }
        report.append("RESULT ").append(if (ok) "ok" else "failed").append('\n')
        Log.i(TAG, "session probe ${if (ok) "passed" else "failed"}")
        val results = Bundle()
        results.putString(REPORT_KEY_STREAMRESULT, "\n" + report.toString())
        finish(if (ok) Activity.RESULT_OK else Activity.RESULT_CANCELED, results)
    }

    private fun run() {
        val context = targetContext
        val controller = MediaController.Builder(context, SessionToken(context, ComponentName(context, PlaybackService::class.java)))
            .setApplicationLooper(Looper.getMainLooper())
            .buildAsync()
            .get(15, TimeUnit.SECONDS)
        try {
            probe(controller)
        } finally {
            onMain { controller.release() }
        }
    }

    private fun probe(c: MediaController) {
        check("a song is current", waitFor(8000) { c.currentMediaItem != null })
        val first = onMain { title(c) }
        check("the session shows its title ($first)", first.isNotEmpty())
        check("next, previous and seek are offered", onMain {
            c.isCommandAvailable(Player.COMMAND_SEEK_TO_NEXT) && c.isCommandAvailable(Player.COMMAND_SEEK_TO_PREVIOUS) &&
                c.isCommandAvailable(Player.COMMAND_SEEK_IN_CURRENT_MEDIA_ITEM)
        })
        check("Like and Close are offered to our own package", onMain {
            c.isSessionCommandAvailable(PlaybackService.LIKE) && c.isSessionCommandAvailable(PlaybackService.CLOSE)
        })

        onMain { c.play() }
        check("play", waitFor(10000) { c.isPlaying })
        onMain { c.pause() }
        check("pause", waitFor(5000) { !c.isPlaying && !c.playWhenReady })
        check("the engine paused too", waitFor(3000) { !EngineSession.snapshot().wantsPlayback })
        onMain { c.play() }
        check("play again", waitFor(10000) { c.isPlaying })
        onMain { c.seekTo(20_000) }
        check("seek to 0:20", waitFor(5000) { c.currentPosition in 19_000..26_000 })
        val sought = onMain { c.currentPosition }
        val advanced = waitFor(5000) { c.currentPosition >= sought + 1500 }
        val seen = onMain { "${c.currentPosition} ms, state ${c.playbackState}, playing ${c.isPlaying}" }
        val engine = EngineSession.snapshot()
        check("the position advances while playing ($sought ms -> $seen; engine ${engine.positionMs} ms, " +
            "status ${engine.status})", advanced)

        onMain { c.seekToNext() }
        check("next", waitFor(10000) { title(c) != first && c.isPlaying })
        val second = onMain { title(c) }
        onMain { c.seekToPrevious() } // under 3 s in: the previous song, not a restart
        check("previous ($second -> $first)", waitFor(10000) { title(c) == first && c.isPlaying })

        val liked = EngineSession.snapshot().liked
        val result = onMain { c.sendCustomCommand(PlaybackService.LIKE, Bundle.EMPTY) }.get(5, TimeUnit.SECONDS)
        check("Like is accepted (result ${result.resultCode})", result.resultCode == 0)
        check("Like toggles the engine's like", waitFor(3000) { EngineSession.snapshot().liked != liked })
        onMain { c.sendCustomCommand(PlaybackService.LIKE, Bundle.EMPTY) }.get(5, TimeUnit.SECONDS)
        check("Like again restores it", waitFor(3000) { EngineSession.snapshot().liked == liked })
    }

    private fun title(c: MediaController) = c.mediaMetadata.title?.toString() ?: ""

    private fun check(name: String, pass: Boolean) {
        ok = ok && pass
        report.append(if (pass) "PASS " else "FAIL ").append(name).append('\n')
    }

    /** Runs on the controller's looper (the main thread) and returns the result. */
    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private fun waitFor(timeoutMs: Long, condition: () -> Boolean): Boolean {
        val end = SystemClock.uptimeMillis() + timeoutMs
        while (SystemClock.uptimeMillis() < end) {
            if (onMain(condition)) return true
            SystemClock.sleep(100)
        }
        return onMain(condition)
    }

    private companion object {
        const val TAG = "ytm.sessionprobe"
    }
}
