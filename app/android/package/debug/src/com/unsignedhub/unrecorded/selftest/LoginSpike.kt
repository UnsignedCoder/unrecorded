package com.unsignedhub.unrecorded.selftest

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.os.Bundle
import android.util.Log
import android.webkit.WebSettings
import androidx.webkit.WebViewCompat
import com.unsignedhub.unrecorded.AndroidHost
import com.unsignedhub.unrecorded.EngineHost
import com.unsignedhub.unrecorded.LoginActivity
import com.unsignedhub.unrecorded.WebBridge
import com.unsignedhub.unrecorded.WebDiagnostics

/**
 * The 14.4.0 sign-in spike (docs/engine/AUTH.md "Android"), debug builds only. A HUMAN signs in:
 * tools/android/login-spike.ps1 starts the API 37 Google APIs emulator with a window and runs
 * `am instrument -w -e timeoutSec 600 com.unsignedhub.unrecorded/.selftest.LoginSpike`; the real
 * LoginActivity opens on Google's real sign-in page and the person types their own credentials.
 * Never run by automated tests or agents.
 *
 * It reports what the spike needs and nothing secret: whether the sign-in completed, the session's
 * cookie NAMES (no values), the WebView's user agent, whether Google showed `disallowed_useragent`,
 * and which hosts the allowlists blocked. The session is dropped (never stored), and the WebView
 * profile is wiped afterwards unless `-e keep 1`.
 */
class LoginSpike : Instrumentation() {
    private var args = Bundle()

    override fun onCreate(arguments: Bundle?) {
        super.onCreate(arguments)
        args = arguments ?: Bundle()
        start()
    }

    override fun onStart() {
        super.onStart()
        val report = StringBuilder()
        val results = Bundle()
        var ok = false
        var host: Activity? = null
        try {
            EngineHost.initialise(targetContext)
            AndroidHost.start(targetContext)
            WebBridge.testResponder = null // the real pages
            WebDiagnostics.debug = true
            WebDiagnostics.clear()
            LoginActivity.sawDisallowedUserAgent = false
            report.append("NOTE WebView ").append(WebViewCompat.getCurrentWebViewPackage(targetContext)?.versionName ?: "?")
                .append(", API ").append(android.os.Build.VERSION.SDK_INT).append('\n')
            report.append("NOTE user agent: ").append(WebSettings.getDefaultUserAgent(targetContext)).append('\n')
            host = startActivitySync(Intent(targetContext, WebTestHostActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
            val timeoutSec = (args.getString("timeoutSec") ?: "600").toLongOrNull() ?: 600
            Log.i(TAG, "sign in on the emulator's screen now (waiting up to $timeoutSec s)")
            val line = nativeSpikeLogin(timeoutSec * 1000)
            ok = line.startsWith("ok") && line.contains("signedIn=1")
            report.append(if (ok) "PASS " else "FAIL ").append("sign-in in the Android WebView: ").append(line).append('\n')
            report.append("NOTE disallowed_useragent seen: ").append(LoginActivity.sawDisallowedUserAgent).append('\n')
            report.append("NOTE hosts the allowlists blocked: ").append(WebDiagnostics.blockedHosts().joinToString(",")).append('\n')
            if (args.getString("keep") != "1") {
                report.append("NOTE WebView profile wiped: ").append(WebBridge.wipeProfile()).append('\n')
            }
        } catch (e: Throwable) {
            report.append("FAIL spike threw ${e.javaClass.name}: ${e.message}\n")
        } finally {
            host?.let { a -> runOnMainSync { a.finish() } }
        }
        report.append(if (ok) "RESULT ok\n" else "RESULT fail\n")
        results.putString(REPORT_KEY_STREAMRESULT, "\n" + report.toString())
        finish(if (ok) Activity.RESULT_OK else Activity.RESULT_CANCELED, results)
    }

    private companion object {
        const val TAG = "ytm.spike"

        @JvmStatic external fun nativeSpikeLogin(timeoutMs: Long): String
    }
}
