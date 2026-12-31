package com.unsignedhub.unrecorded

import android.content.Context
import android.util.Log

/**
 * The Kotlin face of the native EngineHost in libytm_engine.so (ADR-0253, ADR-0286). One per process;
 * the natives are bound by RegisterNatives in JNI_OnLoad, so a signature mismatch fails at load.
 */
object EngineHost {
    private const val TAG = "ytm.host"

    @Volatile
    private var loaded = false

    /** Loads the engine library and passes the app's private directories. Idempotent. */
    fun initialise(context: Context) {
        synchronized(this) {
            if (loaded) return
            System.loadLibrary("ytm_engine")
            val app = context.applicationContext
            nativeInit(app.filesDir.absolutePath, app.noBackupFilesDir.absolutePath, app.cacheDir.absolutePath)
            loaded = true
            AndroidHost.onLibraryLoaded()
            WebBridge.onLibraryLoaded(app)
        }
        Log.i(TAG, "initialised: ${status()}")
    }

    /** Records which component reached the host first ("application", "activity", "service"). */
    fun attach(who: String) = nativeAttach(who)

    fun startTone(): Boolean = nativeStartTone()
    fun stopTone() = nativeStopTone()
    fun mainEntries(): Int = nativeMainEntries()
    fun status(): String = nativeStatus()

    @JvmStatic private external fun nativeInit(filesDir: String, noBackupDir: String, cacheDir: String)
    @JvmStatic private external fun nativeAttach(who: String)
    @JvmStatic private external fun nativeStartTone(): Boolean
    @JvmStatic private external fun nativeStopTone()
    @JvmStatic private external fun nativeMainEntries(): Int
    @JvmStatic private external fun nativeStatus(): String
}