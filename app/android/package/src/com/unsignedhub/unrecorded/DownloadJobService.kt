package com.unsignedhub.unrecorded

import android.app.job.JobInfo
import android.app.job.JobParameters
import android.app.job.JobScheduler
import android.app.job.JobService
import android.content.ComponentName
import android.content.Context
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.os.Handler
import android.os.Looper
import android.os.PersistableBundle
import android.util.Log
import androidx.annotation.RequiresApi

/**
 * Downloads on API 34+ (ROADMAP 14.7.2, ADR-0355): one user-initiated data transfer job for the
 * whole queue. The system runs it while its network constraint holds (Wi-Fi, or any connection if
 * the user allows mobile data), stops it when the network goes and starts it again when it is back,
 * also with the app in the background. It must show its notification within 10 seconds.
 */
@RequiresApi(34)
class DownloadJobService : JobService(), DownloadHost.Runner {
    private val handler = Handler(Looper.getMainLooper())
    private var params: JobParameters? = null
    private var estimate = 0L
    /** The job runs but the engine still sees no usable network: give the slot back after a while. */
    private val giveBack = Runnable { finish(reschedule = true) }

    override fun onStartJob(start: JobParameters): Boolean {
        Log.i(TAG, "job started")
        params = start
        known = true
        setNotification(start, DownloadHost.NOTIFICATION_ID, DownloadHost.notification(this, DownloadHost.state()), JOB_END_NOTIFICATION_POLICY_REMOVE)
        DownloadHost.whenReady { ok ->
            if (params !== start) return@whenReady // stopped meanwhile
            if (!ok) {
                finish(reschedule = false)
                return@whenReady
            }
            DownloadHost.setRunner(this)
        }
        return true
    }

    override fun onStopJob(stopped: JobParameters): Boolean {
        val pending = DownloadHost.state().pending
        Log.i(TAG, "job stopped by the system: reason ${stopped.stopReason}, $pending pending")
        letGo()
        // True = run again when the network is back. The user stopping it is an answer: the queue
        // then waits until the app is opened.
        return pending > 0 && stopped.stopReason != JobParameters.STOP_REASON_USER
    }

    override fun onState(state: DownloadHost.State) {
        val p = params ?: return
        setNotification(p, DownloadHost.NOTIFICATION_ID, DownloadHost.notification(this, state), JOB_END_NOTIFICATION_POLICY_REMOVE)
        val size = if (state.totalBytes > 0) state.totalBytes else TYPICAL_BYTES
        val whole = (state.done + state.pending) * size
        if (whole != estimate) {
            estimate = whole
            updateEstimatedNetworkBytes(p, whole, 0)
        }
        updateTransferredNetworkBytes(p, (state.done * size + state.doneBytes).coerceAtMost(whole), 0)
        if (!state.waiting) handler.removeCallbacks(giveBack)
        else if (!handler.hasCallbacks(giveBack)) handler.postDelayed(giveBack, WAIT_MS)
    }

    override fun onIdle() = finish(reschedule = false)

    override fun onDestroy() {
        letGo()
        super.onDestroy()
    }

    private fun finish(reschedule: Boolean) {
        val p = params ?: return
        Log.i(TAG, if (reschedule) "job handed back: no usable network" else "job done")
        letGo()
        jobFinished(p, reschedule)
    }

    private fun letGo() {
        handler.removeCallbacks(giveBack)
        params = null
        if (DownloadHost.isRunner(this)) DownloadHost.setRunner(null)
    }

    companion object {
        private const val TAG = "ytm.download"
        private const val JOB_ID = 4101
        private const val WIFI_ONLY = "wifiOnly"
        /** A 4-minute song at 128 kbit/s, until the real size is known. */
        private const val TYPICAL_BYTES = 4L * 1024 * 1024
        private const val WAIT_MS = 60_000L
        /** This process scheduled the job or runs it. One left from a killed process waits out a back-off first. */
        private var known = false

        /** Makes sure the job exists with the constraint the settings ask for. Only the visible app may schedule one. */
        fun follow(context: Context, state: DownloadHost.State, visible: Boolean) {
            val scheduler = context.getSystemService(JobScheduler::class.java)
            val existing = scheduler.getPendingJob(JOB_ID)
            if (known && existing != null && existing.extras.getBoolean(WIFI_ONLY) == state.wifiOnly) return
            if (!visible) return // setVisible asks again
            val network = NetworkRequest.Builder().addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)
            if (state.wifiOnly) network.addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED)
            val job = JobInfo.Builder(JOB_ID, ComponentName(context, DownloadJobService::class.java))
                .setUserInitiated(true)
                .setRequiredNetwork(network.build())
                .setEstimatedNetworkBytes(state.pending * TYPICAL_BYTES, 0)
                .setExtras(PersistableBundle().apply { putBoolean(WIFI_ONLY, state.wifiOnly) })
                .build()
            val result = scheduler.schedule(job)
            known = result == JobScheduler.RESULT_SUCCESS
            Log.i(TAG, "job scheduled (wifiOnly=${state.wifiOnly}, pending=${state.pending}): ${if (result == JobScheduler.RESULT_SUCCESS) "ok" else "refused"}")
        }

        fun cancel(context: Context) {
            val scheduler = context.getSystemService(JobScheduler::class.java)
            if (scheduler.getPendingJob(JOB_ID) != null) scheduler.cancel(JOB_ID)
        }
    }
}
