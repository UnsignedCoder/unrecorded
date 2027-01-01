package com.unsignedhub.unrecorded

import android.app.Activity
import android.content.Intent
import android.system.Os
import android.util.Log
import org.qtproject.qt.android.QtActivityBase

/**
 * How the main process outlives Qt (ADR-0292; the default since 14.3, ADR-0336). Destroying
 * MainActivity stops Qt's main() the way Qt's embedded delegate does (terminate, no System.exit)
 * instead of QtActivityBase.onDestroy's `System.exit(0)`, so the process, EngineHost and the playing
 * service survive. Qt can't run main() twice in one process, so the next MainActivity restarts the
 * process through RestartActivity (restartIfQtStopped). The 14.2.0 spike's file switch is gone.
 */
internal object QtLifetime {
    private const val TAG = "ytm.lifetime"

    /** Application.onCreate: Qt's thread must not call exit() when main() returns. */
    fun applyProcessSwitches() {
        Os.setenv("QT_ANDROID_NO_EXIT_CALL", "1", true)
        Log.i(TAG, "keep-process mode: QT_ANDROID_NO_EXIT_CALL=1")
    }

    /**
     * Before QtActivityBase.onDestroy: makes it skip its terminate + System.exit(0). Returns false
     * (and Qt's stock exit runs) when this Qt version has no such field.
     */
    fun retainQt(activity: QtActivityBase): Boolean = try {
        val field = QtActivityBase::class.java.getDeclaredField("m_retainNonConfigurationInstance")
        field.isAccessible = true
        field.setBoolean(activity, true)
        true
    } catch (e: ReflectiveOperationException) {
        Log.e(TAG, "Qt's retain flag not found; using Qt's exit", e)
        false
    }

    /**
     * After it: stop Qt's main() and detach Qt from the activity, keeping the process. If this Qt
     * version lacks one of the private members, the process exits as stock Qt would, rather than
     * stay with Qt half detached.
     */
    fun terminateQt(activity: QtActivityBase) {
        try {
            detachQt(activity)
        } catch (e: ReflectiveOperationException) {
            Log.e(TAG, "detaching Qt failed; exiting as Qt would", e)
            Runtime.getRuntime().exit(0)
        } catch (e: NoSuchElementException) {
            Log.e(TAG, "detaching Qt failed; exiting as Qt would", e)
            Runtime.getRuntime().exit(0)
        }
    }

    private fun detachQt(activity: QtActivityBase) {
        val started = System.nanoTime()
        val native = Class.forName("org.qtproject.qt.android.QtNative")
        val delegateField = QtActivityBase::class.java.getDeclaredField("m_delegate")
        delegateField.isAccessible = true
        val delegate = delegateField.get(activity)
        native.declaredMethods.first { it.name == "unregisterAppStateListener" }
            .apply { isAccessible = true }.invoke(null, delegate)
        native.getDeclaredMethod("terminateQtNativeApplication")
            .apply { isAccessible = true }.invoke(null)
        native.declaredMethods.first { it.name == "setActivity" }
            .apply { isAccessible = true }.invoke(null, null as Activity?)
        // Qt posts setStarted(false) to the Android main thread when main() returns, but it doesn't
        // arrive before the next onCreate (first keep run: QtActivityBase saw isStarted and called
        // restartApplication, which exits). Clear it here, as the embedded delegate's restart path needs.
        native.declaredMethods.first { it.name == "setStarted" }
            .apply { isAccessible = true }.invoke(null, false)
        Log.i(TAG, "Qt terminated in ${(System.nanoTime() - started) / 1_000_000} ms; process kept")
    }

    /**
     * On a relaunch in a kept process: Qt 6.12 can't run main() twice in one process (the spike's
     * second run aborted with "GetMethodID received NULL jclass": terminateQtNativeApplication clears
     * the plugin's JNI class references, which only JNI_OnLoad sets). So the process is restarted the
     * way QtActivityBase.restartApplication does it, and if the engine was playing the new process is
     * told to resume it. Returns true when the restart was started.
     */
    fun restartIfQtStopped(activity: Activity, mainEntries: Int, mainExits: Int, playing: Boolean): Boolean {
        if (mainEntries == 0 || mainExits < mainEntries) return false
        Log.i(TAG, "Qt main() already ran in this process; restarting the process (resume=$playing)")
        // A plain startActivity + exit (QtActivityBase.restartApplication) lost the new activity in
        // the spike: the start went to this dying process. RestartActivity runs in `:restart` and
        // launches MainActivity once this process is gone.
        val restart = Intent(activity, RestartActivity::class.java)
            .putExtra(RestartActivity.EXTRA_MAIN_PID, android.os.Process.myPid())
        if (playing) restart.putExtra(EXTRA_RESUME, true)
        activity.startActivity(restart)
        activity.finish()
        Runtime.getRuntime().exit(0)
        return true
    }

    const val EXTRA_RESUME = "com.unsignedhub.unrecorded.extra.RESUME"
}