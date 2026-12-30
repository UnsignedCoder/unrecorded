package com.unsignedhub.unrecorded

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.media.session.MediaSession
import android.media.session.PlaybackState
import android.os.Build
import android.os.IBinder
import android.util.Log

/**
 * The foreground media service (ADR-0253, ADR-0254). Spike stage (14.2.0): a framework MediaSession
 * over EngineHost's test tone, which proves that playback outlives MainActivity and that a media
 * button starts the engine with the process cold. Media3 and the real player replace the tone in 14.3.
 */
class PlaybackService : Service() {
    private lateinit var session: MediaSession
    private var playing = false

    override fun onCreate() {
        super.onCreate()
        EngineHost.initialise(this)
        EngineHost.attach("service")
        Log.i(TAG, "onCreate: ${EngineHost.status()}")
        val manager = getSystemService(NotificationManager::class.java)
        manager.createNotificationChannel(
            NotificationChannel(CHANNEL, "Playback", NotificationManager.IMPORTANCE_LOW))
        session = MediaSession(this, "Unrecorded").apply {
            setCallback(object : MediaSession.Callback() {
                override fun onPlay() = play()
                override fun onPause() = pause()
                override fun onStop() = stopPlayback()
            })
            setMediaButtonTarget(this)
        }
    }

    /**
     * Where the system sends media buttons once our process is gone (the cold start). API 31+ takes the
     * receiver's component. API 30 takes a PendingIntent that must be mutable, because the system adds
     * the KeyEvent with fillIn() and an immutable intent drops it (found by the 14.2.0 spike); it is
     * explicit, so fillIn can't redirect it (no FILL_IN_COMPONENT).
     */
    private fun setMediaButtonTarget(target: MediaSession) {
        val receiver = ComponentName(this, MediaButtonReceiver::class.java)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            target.setMediaButtonBroadcastReceiver(receiver)
        } else {
            @Suppress("DEPRECATION")
            target.setMediaButtonReceiver(PendingIntent.getBroadcast(this, 0,
                Intent(Intent.ACTION_MEDIA_BUTTON).setComponent(receiver), PendingIntent.FLAG_MUTABLE))
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        // startForegroundService() needs startForeground() within 5 s, whatever the command.
        goForeground()
        when (intent?.action) {
            ACTION_PLAY -> play()
            ACTION_PAUSE -> pause()
            ACTION_TOGGLE -> if (playing) pause() else play()
            ACTION_STOP -> stopPlayback()
        }
        return START_NOT_STICKY
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        Log.i(TAG, "onTaskRemoved (playing=$playing): ${EngineHost.status()}")
        if (!playing) stopPlayback()
    }

    override fun onDestroy() {
        Log.i(TAG, "onDestroy: ${EngineHost.status()}")
        EngineHost.stopTone()
        session.release()
        super.onDestroy()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    private fun play() {
        playing = EngineHost.startTone()
        session.isActive = true
        setState(if (playing) PlaybackState.STATE_PLAYING else PlaybackState.STATE_ERROR)
        goForeground()
        Log.i(TAG, "play: ${EngineHost.status()}")
    }

    private fun pause() {
        EngineHost.stopTone()
        playing = false
        setState(PlaybackState.STATE_PAUSED)
        goForeground()
        Log.i(TAG, "pause: ${EngineHost.status()}")
    }

    private fun stopPlayback() {
        EngineHost.stopTone()
        playing = false
        setState(PlaybackState.STATE_STOPPED)
        session.isActive = false
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
        Log.i(TAG, "stop: ${EngineHost.status()}")
    }

    private fun setState(state: Int) {
        session.setPlaybackState(PlaybackState.Builder()
            .setActions(PlaybackState.ACTION_PLAY or PlaybackState.ACTION_PAUSE or
                PlaybackState.ACTION_PLAY_PAUSE or PlaybackState.ACTION_STOP)
            .setState(state, PlaybackState.PLAYBACK_POSITION_UNKNOWN, 1f)
            .build())
    }

    private fun goForeground() {
        val notification = Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.ic_media_play)
            .setContentTitle("Unrecorded")
            .setContentText(if (playing) "Test tone (spike)" else "Paused")
            .setStyle(Notification.MediaStyle().setMediaSession(session.sessionToken))
            .setOngoing(playing)
            .build()
        startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
    }

    companion object {
        private const val TAG = "ytm.playback"
        private const val CHANNEL = "playback"
        private const val NOTIFICATION_ID = 1
        const val ACTION_PLAY = "com.unsignedhub.unrecorded.action.PLAY"
        const val ACTION_PAUSE = "com.unsignedhub.unrecorded.action.PAUSE"
        const val ACTION_TOGGLE = "com.unsignedhub.unrecorded.action.TOGGLE"
        const val ACTION_STOP = "com.unsignedhub.unrecorded.action.STOP"

        fun send(context: Context, action: String) {
            context.startForegroundService(Intent(context, PlaybackService::class.java).setAction(action))
        }
    }
}