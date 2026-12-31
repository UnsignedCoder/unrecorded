package com.unsignedhub.unrecorded.selftest

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.os.Bundle
import android.os.SystemClock
import android.util.Log

/**
 * The phone UI's test hook (ROADMAP 14.2.6, ADR-0325), debug builds only: drives MobilePlatform's
 * calls end to end (C++ → JNI → AndroidUi → the system) on an emulator, where nobody can tap
 * through every screen. `am instrument -w -e actions "state,haptic:confirm,wait:2000"
 * com.unsignedhub.unrecorded/.selftest.UiCheck`; tools/android/ui-check.ps1 runs it.
 * It starts MainActivity, waits for Qt's UI library to bind the natives, then runs each action
 * (a closed list, handled by MobilePlatformAndroid.cpp) and prints one line per action.
 */
class UiCheck : Instrumentation() {
    private var args = Bundle()

    override fun onCreate(arguments: Bundle?) {
        super.onCreate(arguments)
        args = arguments ?: Bundle()
        start()
    }

    override fun onStart() {
        super.onStart()
        val results = Bundle()
        val report = StringBuilder()
        var ok = true
        try {
            val launch = Intent(Intent.ACTION_MAIN)
                .setClassName(targetContext, "com.unsignedhub.unrecorded.MainActivity")
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            startActivitySync(launch)
            val ready = waitForNatives()
            report.append(if (ready) "PASS" else "FAIL").append(" natives bound\n")
            ok = ready
            if (ready) {
                for (action in (args.getString("actions") ?: "state").split(',').map { it.trim() }.filter { it.isNotEmpty() }) {
                    if (action.startsWith("wait:")) {
                        SystemClock.sleep(action.removePrefix("wait:").toLongOrNull()?.coerceIn(0L, 60_000L) ?: 0L)
                        continue
                    }
                    val answer = nativeRun(action)
                    val pass = !answer.startsWith("refused")
                    ok = ok && pass
                    report.append(if (pass) "PASS " else "FAIL ").append(action).append(": ").append(answer).append('\n')
                    Log.i(TAG, "$action: $answer")
                }
            }
        } catch (e: Throwable) {
            ok = false
            report.append("FAIL ui-check threw ${e.javaClass.name}: ${e.message}\n")
        }
        report.append(if (ok) "RESULT ok\n" else "RESULT fail\n")
        results.putString(REPORT_KEY_STREAMRESULT, "\n" + report.toString())
        finish(if (ok) Activity.RESULT_OK else Activity.RESULT_CANCELED, results)
    }

    /** The natives are bound once Qt's main() created MobilePlatform: retry until then (30 s). */
    private fun waitForNatives(): Boolean {
        val until = SystemClock.uptimeMillis() + 30_000
        while (SystemClock.uptimeMillis() < until) {
            try {
                nativeRun("ping")
                return true
            } catch (e: UnsatisfiedLinkError) {
                SystemClock.sleep(200)
            }
        }
        return false
    }

    private companion object {
        const val TAG = "ytm.uicheck"

        @JvmStatic external fun nativeRun(action: String): String
    }
}
