package com.unsignedhub.unrecorded

import android.app.Application
import android.util.Log
import org.qtproject.qt.android.bindings.QtApplication

/**
 * The app process's Application (ADR-0253). In the main process it loads libytm_engine.so and hands
 * EngineHost the app's directories, before any activity or service exists, so the engine never
 * depends on Qt's main() being alive. Other processes (`:jsbox`, ADR-0255) load nothing.
 */
class UnrecordedApplication : QtApplication() {
    override fun onCreate() {
        super.onCreate()
        if (Application.getProcessName() != packageName) {
            Log.i(TAG, "process ${Application.getProcessName()}: no engine")
            return
        }
        Diagnostics.installCrashWriter(this) // first: a crash during start-up is the one worth having
        QtLifetime.applyProcessSwitches()
        AndroidHost.start(this) // the context, before the library: engine threads may call it at once
        DownloadHost.start(this) // as above: the engine tells it about leftover downloads
        EngineHost.initialise(this)
        Diagnostics.recordExitReasons(this) // needs the library (CrashTrace); runs on its own thread
    }

    private companion object {
        const val TAG = "ytm.app"
    }
}