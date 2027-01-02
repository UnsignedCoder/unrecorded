package com.unsignedhub.unrecorded

import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.IBinder
import android.os.PowerManager
import android.util.Log

/**
 * Downloads on API 30-33 (ROADMAP 14.7.2, ADR-0355), which have no user-initiated jobs: a dataSync
 * foreground service. It starts while the app is in front and stays until the queue is empty, also
 * while it waits for Wi-Fi, because from API 31 on it couldn't start again from the background.
 * The CPU is kept awake only while bytes can move.
 */
class DownloadService : Service(), DownloadHost.Runner {
    private val wake by lazy {
        getSystemService(PowerManager::class.java).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "unrecorded:downloads")
            .apply { setReferenceCounted(false) }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        try {
            startForeground(DownloadHost.NOTIFICATION_ID, DownloadHost.notification(this, DownloadHost.state()),
                ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        } catch (e: IllegalStateException) {
            // API 31+: a restart by the system while the app is in the background. The queue is
            // saved and goes on when the app is opened.
            Log.w(TAG, "no foreground now: ${e.message}")
            stopSelf()
            return START_NOT_STICKY
        }
        if (DownloadHost.isRunner(this)) return START_STICKY
        Log.i(TAG, "service started")
        DownloadHost.whenReady { ok -> if (ok) DownloadHost.setRunner(this) else stopSelf() }
        return START_STICKY // killed for memory: come back and resume
    }

    override fun onState(state: DownloadHost.State) {
        hold(!state.waiting)
        getSystemService(NotificationManager::class.java).notify(DownloadHost.NOTIFICATION_ID, DownloadHost.notification(this, state))
    }

    override fun onIdle() {
        Log.i(TAG, "service done")
        letGo()
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    override fun onDestroy() {
        letGo()
        super.onDestroy()
    }

    private fun letGo() {
        hold(false)
        if (DownloadHost.isRunner(this)) DownloadHost.setRunner(null)
    }

    private fun hold(on: Boolean) {
        if (on == wake.isHeld) return
        if (on) wake.acquire(WAKE_LIMIT_MS) else wake.release()
    }

    companion object {
        private const val TAG = "ytm.download"
        /** Progress renews it; a stuck download can't hold the CPU forever. */
        private const val WAKE_LIMIT_MS = 10 * 60 * 1000L

        fun start(context: Context) {
            try {
                context.startForegroundService(Intent(context, DownloadService::class.java))
            } catch (e: IllegalStateException) {
                Log.w(TAG, "service not started: ${e.message}") // setVisible tries again
            }
        }
    }
}
