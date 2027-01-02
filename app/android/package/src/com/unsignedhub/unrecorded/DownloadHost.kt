package com.unsignedhub.unrecorded

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.util.Log
import org.json.JSONObject

/**
 * Keeps the engine's download queue and the system's permission to transfer together (ROADMAP
 * 14.7.2, ADR-0355). The engine holds the queue and does the work, but only while a [Runner] runs:
 * [DownloadJobService] (a user-initiated data transfer job) on API 34+, [DownloadService] (a
 * dataSync foreground service) on API 30-33. This object starts one when something is pending and
 * tells it what to show. Everything here runs on the main thread, except [onNativeChanged].
 */
object DownloadHost {
    private const val TAG = "ytm.download"
    const val NOTIFICATION_ID = 41
    private const val CHANNEL = "downloads"
    /** The system drops faster notification updates. */
    private const val UPDATE_MS = 1000L

    /** The queue in one look (DownloadJni.cpp nativeState). */
    data class State(
        val engine: Boolean = false,
        val pending: Int = 0,
        val done: Int = 0,
        val total: Int = 0,
        val wifiOnly: Boolean = true,
        /** The network policy holds the queue: no Wi-Fi, or no network. */
        val waiting: Boolean = false,
        val offline: Boolean = false,
        val title: String = "",
        val doneBytes: Long = 0,
        val totalBytes: Long = 0,
    )

    /** What keeps the process alive and lets it use the network. */
    interface Runner {
        fun onState(state: State)
        /** Nothing is pending any more: take the notification away and stop. */
        fun onIdle()
    }

    private lateinit var app: Context
    private val main = Handler(Looper.getMainLooper())
    private var runner: Runner? = null
    private var visible = false
    private var lastSync = 0L
    private val sync = Runnable { syncNow() }

    fun start(context: Context) {
        app = context.applicationContext
    }

    fun state(): State = try {
        val o = JSONObject(nativeState())
        State(o.optBoolean("engine"), o.optInt("pending"), o.optInt("done"), o.optInt("total"), o.optBoolean("wifiOnly", true),
            o.optBoolean("waiting"), o.optBoolean("offline"), o.optString("title"), o.optLong("doneBytes"), o.optLong("totalBytes"))
    } catch (e: Exception) {
        Log.e(TAG, "unreadable state", e)
        State()
    }

    /** From engine threads, on every change: read once per second at most, the first at once. */
    @JvmStatic
    fun onNativeChanged() {
        main.post {
            if (main.hasCallbacks(sync)) return@post
            val wait = lastSync + UPDATE_MS - android.os.SystemClock.uptimeMillis()
            main.postDelayed(sync, wait.coerceIn(0, UPDATE_MS))
        }
    }

    /**
     * The activity came to the front or left it. Jobs and foreground services may only be started
     * from the front, so downloads that couldn't start before get their chance here.
     */
    fun setVisible(on: Boolean) {
        visible = on
        if (on) onNativeChanged()
    }

    /** A job or service runs (or, with null, stopped): it alone lets the engine download. */
    fun setRunner(next: Runner?) {
        runner = next
        nativeSetAllowed(next != null)
        // After a stop, look again shortly: a song queued while the old job was still ending would
        // have found that job and waited for it.
        if (next != null) onNativeChanged() else main.postDelayed({ onNativeChanged() }, 2 * UPDATE_MS)
    }

    fun isRunner(candidate: Runner) = runner === candidate

    private fun syncNow() {
        lastSync = android.os.SystemClock.uptimeMillis()
        val s = state()
        if (!s.engine) return
        val now = runner
        when {
            now != null && s.pending == 0 -> now.onIdle()
            now != null -> {
                if (Build.VERSION.SDK_INT >= 34) DownloadJobService.follow(app, s, visible)
                now.onState(s)
            }
            s.pending == 0 -> if (Build.VERSION.SDK_INT >= 34) DownloadJobService.cancel(app)
            Build.VERSION.SDK_INT >= 34 -> DownloadJobService.follow(app, s, visible)
            visible -> DownloadService.start(app)
        }
    }

    /** Creates the engine if a job started this process without the UI, then calls [then] on the main thread. */
    fun whenReady(then: (Boolean) -> Unit) {
        Thread({
            val ok = nativeEnsureEngine()
            main.post { then(ok) }
        }, "ytm-downloads").start()
    }

    fun cancelAll() {
        Log.i(TAG, "cancelled from the notification")
        nativeCancel()
    }

    // --- The notification ---

    fun notification(context: Context, s: State): Notification {
        val manager = context.getSystemService(NotificationManager::class.java)
        if (manager.getNotificationChannel(CHANNEL) == null) {
            manager.createNotificationChannel(NotificationChannel(CHANNEL, "Downloads", NotificationManager.IMPORTANCE_LOW).apply {
                description = "Progress of songs you download"
                setShowBadge(false)
            })
        }
        val open = PendingIntent.getActivity(context, 1,
            Intent(context, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        val cancel = PendingIntent.getBroadcast(context, 2, Intent(context, DownloadCancelReceiver::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        val total = s.total.coerceAtLeast(s.pending)
        val builder = Notification.Builder(context, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentIntent(open)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setShowWhen(false)
            .setCategory(Notification.CATEGORY_PROGRESS)
            .addAction(Notification.Action.Builder(null, "Cancel", cancel).build())
        if (Build.VERSION.SDK_INT >= 31) builder.setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE)
        when {
            !s.engine || s.pending == 0 -> builder.setContentTitle("Downloading").setProgress(0, 0, true)
            s.waiting -> builder.setContentTitle(if (s.offline) "Waiting for a connection" else "Waiting for Wi-Fi")
                .setContentText(if (s.pending == 1) "1 song to download" else "${s.pending} songs to download")
            else -> {
                builder.setContentTitle(if (total <= 1) "Downloading" else "Downloading ${(s.done + 1).coerceAtMost(total)} of $total")
                    .setContentText(s.title)
                // Whole songs plus the running one's share, in thousandths.
                val part = if (s.totalBytes > 0) (s.doneBytes * 1000 / s.totalBytes).toInt() else 0
                builder.setProgress(total * 1000, s.done * 1000 + part, s.done == 0 && part == 0)
            }
        }
        return builder.build()
    }

    // --- Debug builds (the emulator checks, tools/android/downloads-check.ps1) ---

    fun enableFixtures(): Boolean = nativeEnableFixtures()
    fun ensureEngine(): Boolean = nativeEnsureEngine()
    fun queueFixtures(): Boolean = nativeQueueFixtures()
    fun setWifiOnly(on: Boolean) = nativeSetWifiOnly(on)

    @JvmStatic private external fun nativeEnsureEngine(): Boolean
    @JvmStatic private external fun nativeState(): String
    @JvmStatic private external fun nativeSetAllowed(allowed: Boolean)
    @JvmStatic private external fun nativeCancel()
    @JvmStatic private external fun nativeEnableFixtures(): Boolean
    @JvmStatic private external fun nativeQueueFixtures(): Boolean
    @JvmStatic private external fun nativeSetWifiOnly(on: Boolean)
}

/** The notification's Cancel button. Not exported. */
class DownloadCancelReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) = DownloadHost.cancelAll()
}
