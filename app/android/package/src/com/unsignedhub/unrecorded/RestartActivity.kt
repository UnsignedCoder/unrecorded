package com.unsignedhub.unrecorded

import android.app.Activity
import android.app.ActivityManager
import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log

/**
 * Restarts the main process for a new Qt run (ADR-0292). Qt 6.12 runs main() once per process, so a
 * MainActivity launched into a process whose Qt has already stopped starts this activity, which
 * lives in its own `:restart` process, and exits. This activity waits until the main process is gone,
 * launches MainActivity in a fresh process (passing the resume flag on) and finishes. Not
 * exported; it never reads anything from its intent but the boolean resume flag.
 */
class RestartActivity : Activity() {
    private val handler = Handler(Looper.getMainLooper())
    private var waited = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val mainPid = intent.getIntExtra(EXTRA_MAIN_PID, -1)
        val resume = intent.getBooleanExtra(QtLifetime.EXTRA_RESUME, false)
        Log.i(TAG, "waiting for pid $mainPid to exit (resume=$resume)")
        handler.post(object : Runnable {
            override fun run() {
                if (isAlive(mainPid) && waited < 40) {
                    waited++
                    handler.postDelayed(this, 50)
                    return
                }
                Log.i(TAG, "main process gone after ${waited * 50} ms; launching MainActivity")
                val launch = Intent(this@RestartActivity, MainActivity::class.java)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
                if (resume) launch.putExtra(QtLifetime.EXTRA_RESUME, true)
                startActivity(launch)
                // Not killed here: in the spike, killing this process right after startActivity left the
                // launch pending until something else started the main process. It's left to be cached.
                finish()
            }
        })
    }

    private fun isAlive(pid: Int): Boolean {
        if (pid <= 0) return false
        val manager = getSystemService(ActivityManager::class.java)
        return manager.runningAppProcesses?.any { it.pid == pid } == true
    }

    companion object {
        private const val TAG = "ytm.restart"
        const val EXTRA_MAIN_PID = "com.unsignedhub.unrecorded.extra.MAIN_PID"
    }
}