package com.unsignedhub.unrecorded.selftest

import android.app.Activity
import android.app.Instrumentation
import android.os.Bundle
import android.util.Log
import com.unsignedhub.unrecorded.AndroidHost
import com.unsignedhub.unrecorded.EngineHost

/**
 * The AndroidHost self-test (ROADMAP 14.2.2, 14.1.3; ADR-0293), debug builds only. A plain
 * Instrumentation, so no test library is added to the build: `am instrument -w -e userCa <path>
 * -e tlsUrl <url> -e proxy <host:port> [-e playerJs <base.js> -e playerPairs <pairs.json>]
 * com.unsignedhub.unrecorded/.selftest.HostSelfTest`. The player fixture drives the JS sandbox's
 * signature/n-param checks (14.1.6); without it they are skipped.
 * The checks run in native code (HostSelfTest.cpp) against the real C++ AndroidHost; this class
 * adds the AndroidCAStore check that needs Java, and reports the result to `am instrument`.
 */
class HostSelfTest : Instrumentation() {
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
            // UnrecordedApplication already did this in the main process; idempotent.
            EngineHost.initialise(targetContext)
            AndroidHost.start(targetContext)
            val userCa = args.getString("userCa") ?: ""
            if (userCa.isNotEmpty()) {
                val users = AndroidHost.caStoreAliasCount("user:")
                val pass = users >= 1
                ok = ok && pass
                report.append(if (pass) "PASS" else "FAIL").append(" AndroidCAStore lists the user-installed CA under user: ($users)\n")
            }
            val native = nativeRun(userCa, args.getString("tlsUrl") ?: "", args.getString("proxy") ?: "",
                args.getString("playerJs") ?: "", args.getString("playerPairs") ?: "")
            report.append(native)
            ok = ok && native.trimEnd().endsWith("RESULT ok")
        } catch (e: Throwable) {
            ok = false
            report.append("FAIL self-test threw ${e.javaClass.name}: ${e.message}\n")
        }
        Log.i(TAG, "self-test ${if (ok) "passed" else "failed"}")
        results.putString(REPORT_KEY_STREAMRESULT, "\n" + report.toString())
        finish(if (ok) Activity.RESULT_OK else Activity.RESULT_CANCELED, results)
    }

    private companion object {
        const val TAG = "ytm.selftest"

        @JvmStatic external fun nativeRun(userCaPath: String, tlsUrl: String, expectProxy: String, playerJs: String, playerPairs: String): String
    }
}
