package com.unsignedhub.unrecorded.selftest

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.SystemClock
import android.util.Log
import android.view.WindowManager
import android.webkit.CookieManager
import android.webkit.WebResourceResponse
import android.webkit.WebSettings
import android.webkit.WebView
import androidx.webkit.ProxyConfig
import androidx.webkit.ProxyController
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import com.unsignedhub.unrecorded.AndroidHost
import com.unsignedhub.unrecorded.EngineHost
import com.unsignedhub.unrecorded.FallbackPlayer
import com.unsignedhub.unrecorded.LoginActivity
import com.unsignedhub.unrecorded.WebDiagnostics
import com.unsignedhub.unrecorded.WebBridge
import java.io.ByteArrayInputStream
import java.io.File
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * The WebView self-test (ROADMAP 14.4.1-14.4.4, ADR-0348), debug builds only:
 * `am instrument -w com.unsignedhub.unrecorded/.selftest.WebSelfTest` (tools/android/login-selftest.ps1).
 *
 * No live Google: every allowlisted URL is answered by [respond] from this APK's debug assets
 * (fake sign-in, fake YouTube Music, fake watch page), anything else is a 404, and the WebView's
 * proxy is pointed at a closed local port so nothing that slips past would leave the device.
 * The engine side is real: RunInteractiveLogin -> PlatformLogin -> LoginActivity -> CookieManager ->
 * JNI -> CredentialStore (WebSelfTest.cpp), and FallbackBackend -> FallbackPlayer and back.
 */
class WebSelfTest : Instrumentation() {
    private val report = StringBuilder()
    private var ok = true
    private val seen: MutableList<Uri> = Collections.synchronizedList(ArrayList())

    override fun onCreate(arguments: Bundle?) {
        super.onCreate(arguments)
        start()
    }

    override fun onStart() {
        super.onStart()
        val results = Bundle()
        try {
            EngineHost.initialise(targetContext)
            AndroidHost.start(targetContext)
            setUp()
            testGuard()
            testCancel()
            testAddAccountAndSignOutDuringSignIn()
            testSignIn()
            testCookiesFile()
            testFallback()
            testWipe()
            testSignInAfterWipe()
        } catch (e: Throwable) {
            check(false, "self-test threw ${e.javaClass.name}: ${e.message}")
        } finally {
            tearDown()
        }
        report.append(if (ok) "RESULT ok\n" else "RESULT fail\n")
        Log.i(TAG, "web self-test ${if (ok) "passed" else "failed"}")
        results.putString(REPORT_KEY_STREAMRESULT, "\n" + report.toString())
        finish(if (ok) Activity.RESULT_OK else Activity.RESULT_CANCELED, results)
    }

    // --- Harness ---

    private fun check(pass: Boolean, name: String, detail: String = "") {
        ok = ok && pass
        val line = (if (pass) "PASS " else "FAIL ") + name + (if (detail.isEmpty()) "" else ": $detail")
        report.append(line).append('\n')
        if (pass) Log.i(TAG, line) else Log.e(TAG, line)
    }

    private fun note(text: String) {
        report.append("NOTE ").append(text).append('\n')
        Log.i(TAG, "NOTE $text")
    }

    private fun waitFor(timeoutMs: Long, condition: () -> Boolean): Boolean {
        val end = SystemClock.uptimeMillis() + timeoutMs
        while (SystemClock.uptimeMillis() < end) {
            if (condition()) return true
            SystemClock.sleep(100)
        }
        return condition()
    }

    private fun <T> onMain(block: () -> T): T {
        var result: T? = null
        runOnMainSync { result = block() }
        @Suppress("UNCHECKED_CAST")
        return result as T
    }

    /** Runs a script in the page and returns its JSON result ("null" on a timeout). */
    private fun js(view: WebView, script: String): String {
        val done = CountDownLatch(1)
        var value = "null"
        runOnMainSync { view.evaluateJavascript(script) { v -> value = v ?: "null"; done.countDown() } }
        done.await(5, TimeUnit.SECONDS)
        return value
    }

    private fun sawHost(host: String) = synchronized(seen) { seen.any { it.host == host } }
    private fun sawPath(host: String, path: String) = synchronized(seen) { seen.any { it.host == host && it.path == path } }
    private fun report(key: String): String? = synchronized(seen) {
        seen.lastOrNull { it.path == "/selftest-report" && it.getQueryParameter(key) != null }?.getQueryParameter(key)
    }

    /** The fake internet: allowlisted URLs only reach this (the gate runs first). */
    private fun respond(url: Uri): WebResourceResponse {
        seen.add(url)
        val page = when {
            url.host == "accounts.google.com" && (url.path == "/ServiceLogin" || url.path == "/AddSession") -> "signin.html"
            url.host == "music.youtube.com" && (url.path == "/" || url.path.isNullOrEmpty()) -> "ytm-home.html"
            url.host == "music.youtube.com" && url.path == "/watch" -> "watch.html"
            url.host == "www.youtube.com" && url.path == "/selftest-frame" -> "frame.html"
            else -> null
        }
        if (page == null) {
            val code = if (url.path == "/selftest-report") 204 else 404
            return WebResourceResponse("text/plain", "utf-8", code, if (code == 204) "No Content" else "Not Found", emptyMap(), ByteArrayInputStream(ByteArray(0)))
        }
        val bytes = context.assets.open("selftest/$page").use { it.readBytes() }
        return WebResourceResponse("text/html", "utf-8", 200, "OK", mapOf("Cache-Control" to "no-store"), ByteArrayInputStream(bytes))
    }

    private var host: Activity? = null

    private fun setUp() {
        WebDiagnostics.debug = true
        WebDiagnostics.clear()
        WebBridge.testResponder = { respond(it) }
        note("WebView ${WebViewCompat.getCurrentWebViewPackage(targetContext)?.versionName ?: "?"}, API ${android.os.Build.VERSION.SDK_INT}")
        if (WebViewFeature.isFeatureSupported(WebViewFeature.PROXY_OVERRIDE)) {
            val set = CountDownLatch(1)
            onMain {
                ProxyController.getInstance().setProxyOverride(
                    ProxyConfig.Builder().addProxyRule("127.0.0.1:9").build(), { it.run() }, { set.countDown() })
            }
            check(set.await(5, TimeUnit.SECONDS), "WebView proxy pointed at a closed local port (nothing leaves the device)")
        } else {
            note("PROXY_OVERRIDE unsupported: the responder alone answers every allowed URL")
        }
        // The WebView profile starts empty, so cookies seen later are this test's own.
        onMain { CookieManager.getInstance().removeAllCookies(null); CookieManager.getInstance().flush() }
        host = startActivitySync(Intent(targetContext, WebTestHostActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        waitForIdleSync()
    }

    private fun tearDown() {
        try {
            nativeFallback("destroy", 0)
            WebBridge.testResponder = null
            if (WebViewFeature.isFeatureSupported(WebViewFeature.PROXY_OVERRIDE)) {
                onMain { ProxyController.getInstance().clearProxyOverride({ it.run() }, {}) }
            }
            host?.let { a -> runOnMainSync { a.finish() } }
            File(targetContext.cacheDir, SelfTestDocsProvider.DIR).deleteRecursively()
        } catch (e: Throwable) {
            note("tear-down: ${e.javaClass.simpleName}")
        }
    }

    private fun loginActivity(): LoginActivity? = LoginActivity.current?.get()

    private fun waitForLoginPage(path: String): LoginActivity? {
        val shown = waitFor(15_000) { loginActivity()?.webView != null && sawPath("accounts.google.com", path) }
        if (!shown) return null
        val activity = loginActivity() ?: return null
        val view = activity.webView ?: return null
        waitFor(10_000) { js(view, "document.title").contains("signin") }
        return activity
    }

    private fun awaitLogin(timeoutMs: Long = 20_000) = nativeAwaitLogin(timeoutMs, targetContext.cacheDir.absolutePath)

    // --- 14.4.1: LoginActivity ---

    /** Opened with no sign-in waiting (a stray intent): it closes at once and asks for nothing. */
    private fun testGuard() {
        val monitor = addMonitor(LoginActivity::class.java.name, null, false)
        targetContext.startActivity(Intent(targetContext, LoginActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        val opened = waitForMonitorWithTimeout(monitor, 10_000)
        removeMonitor(monitor)
        check(opened != null && waitFor(5_000) { opened.isFinishing || opened.isDestroyed }, "LoginActivity with no sign-in waiting closes at once")
        check(loginActivity() == null && !sawHost("accounts.google.com"), "and loads nothing")
    }

    private fun testCancel() {
        nativeStartLogin(false, false)
        val activity = waitForLoginPage("/ServiceLogin")
        check(activity != null, "sign-in opens LoginActivity on the (fake) ServiceLogin page")
        if (activity == null) {
            nativeStopLogin(); awaitLogin(); return
        }
        val url = onMain { activity.webView?.url } ?: ""
        check(url.startsWith(LoginActivity.SIGN_IN_URL.substringBefore('?')) && url.contains("continue=https%3A%2F%2Fmusic.youtube.com%2F"),
            "start page is Google's passive sign-in continuing to YouTube Music")
        runOnMainSync { activity.finish() } // the toolbar's Cancel
        val result = awaitLogin()
        check(result.startsWith("error") && result.contains("ancel"), "Cancel ends the sign-in as Cancelled", result)
        check(waitFor(5_000) { loginActivity() == null }, "LoginActivity is gone")
    }

    private fun testAddAccountAndSignOutDuringSignIn() {
        nativeStartLogin(true, false)
        val activity = waitForLoginPage("/AddSession")
        check(activity != null, "add-account (1.7.3) opens Google's AddSession page")
        nativeStopLogin() // sign-out while the screen is open
        val result = awaitLogin()
        check(result.startsWith("error") && result.contains("ancel"), "sign-out during sign-in cancels it", result)
        check(waitFor(5_000) { loginActivity() == null }, "and closes the sign-in screen")
    }

    private fun testSignIn() {
        WebDiagnostics.clear()
        nativeStartLogin(false, false)
        val activity = waitForLoginPage("/ServiceLogin")
        check(activity != null, "sign-in page shown")
        if (activity == null) {
            nativeStopLogin(); awaitLogin(); return
        }
        val view = activity.webView!!

        // Settings and window (PLATFORM_ANDROID.md "Login, fallback and cookies").
        val settings = onMain {
            val s = view.settings
            listOf(s.javaScriptEnabled, !s.allowFileAccess, !s.allowContentAccess, s.safeBrowsingEnabled,
                s.mixedContentMode == WebSettings.MIXED_CONTENT_NEVER_ALLOW, !s.supportMultipleWindows(),
                !CookieManager.getInstance().acceptThirdPartyCookies(view))
        }
        check(settings.all { it }, "WebView settings: JS on; file/content access off; Safe Browsing on; no mixed content, popups or third-party cookies", settings.toString())
        val flags = onMain { activity.window.attributes.flags }
        check(flags and WindowManager.LayoutParams.FLAG_SECURE != 0, "FLAG_SECURE on the sign-in window")
        check(onMain { activity.window.decorView.findViewById<android.view.View>(android.R.id.content).let { c -> (c as android.view.ViewGroup).getChildAt(0).filterTouchesWhenObscured } },
            "touches are filtered while another window covers the sign-in")
        check(js(view, "document.title") == "\"signin undefined none\"", "no JavaScript bridge in the sign-in page", js(view, "document.title"))

        // Hostile parts of the page: an off-site link, plain http, an image, a frame, a fetch.
        js(view, "document.getElementById('evil').click()")
        SystemClock.sleep(1500)
        js(view, "document.getElementById('http').click()")
        SystemClock.sleep(1500)
        val still = onMain { view.url } ?: ""
        check(Uri.parse(still).host == "accounts.google.com", "off-site and http links open nowhere", still)
        check(!sawHost("evil.example"), "no request to a non-Google host reached the network layer")
        check(WebDiagnostics.blockedHosts().contains("evil.example"), "the allowlist blocked them", WebDiagnostics.blockedHosts().toString())

        // "Sign in": the fake form continues to music.youtube.com, which sets the fake session.
        js(view, "document.getElementById('f').submit()")
        val result = awaitLogin()
        check(result.startsWith("ok") && result.contains("fake=1"), "the session reaches the engine through JNI", result)
        check(result.contains("stored=1"), "and round-trips through CredentialStore (Keystore-sealed)", result)
        check(waitFor(5_000) { loginActivity() == null }, "LoginActivity closes after the sign-in")
    }

    // --- 14.4.3: cookies.txt ---

    private fun testCookiesFile() {
        val dir = File(targetContext.cacheDir, SelfTestDocsProvider.DIR)
        dir.mkdirs()
        File(dir, "junk.txt").writeText("<html>not a cookie file</html>\n")
        File(dir, "cookies.txt").writeText(
            "# Netscape HTTP Cookie File\n" +
                ".youtube.com\tTRUE\t/\tTRUE\t4102444800\tSAPISID\tselftest-fake-sapisid-0000\n" +
                "#HttpOnly_.youtube.com\tTRUE\t/\tTRUE\t4102444800\tSID\tselftest-fake-sid-file\n" +
                ".google.com\tTRUE\t/\tTRUE\t4102444800\tLSID\tselftest-not-for-youtube\n")
        val picks = Collections.synchronizedList(ArrayList<Intent>())
        val monitor = object : ActivityMonitor() {
            override fun onStartActivity(intent: Intent): ActivityResult? {
                if (intent.action != Intent.ACTION_OPEN_DOCUMENT) return null
                picks.add(intent)
                val name = if (picks.size == 1) "junk.txt" else "cookies.txt"
                return ActivityResult(Activity.RESULT_OK, Intent().setData(SelfTestDocsProvider.uri(name)))
            }
        }
        addMonitor(monitor)
        try {
            nativeStartLogin(false, true)
            val result = awaitLogin()
            check(result.startsWith("ok") && result.contains("cookies=2") && result.contains("fake=1") && result.contains("stored=1"),
                "cookies.txt: youtube.com cookies only, through the desktop parser, into CredentialStore", result)
            val first = picks.firstOrNull()
            check(first != null && first.type == "text/plain" && first.hasCategory(Intent.CATEGORY_OPENABLE), "ACTION_OPEN_DOCUMENT for text/plain")
            check(picks.size == 2, "a file that isn't a cookies.txt is refused and the picker reopens", "picks=${picks.size}")
            check(targetContext.contentResolver.persistedUriPermissions.isEmpty(), "no URI permission persisted")
        } finally {
            removeMonitor(monitor)
        }
        check(waitFor(5_000) { loginActivity() == null }, "the import screen closes")
    }

    // --- 14.4.4: fallback player ---

    private fun fallback(cmd: String, arg: Long = 0) = nativeFallback(cmd, arg)
    private fun field(state: String, key: String) = Regex("$key=(\\S+)").find(state)?.groupValues?.get(1) ?: ""

    private fun testFallback() {
        val docStart = WebViewFeature.isFeatureSupported(WebViewFeature.DOCUMENT_START_SCRIPT)
        val listener = WebViewFeature.isFeatureSupported(WebViewFeature.WEB_MESSAGE_LISTENER)
        note("DOCUMENT_START_SCRIPT=$docStart WEB_MESSAGE_LISTENER=$listener")
        val started = fallback("start")
        if (!docStart || !listener) {
            check(started.startsWith("error WebViewOutdated"), "without the WebView features the fallback refuses to start (WebViewOutdated)", started)
            return
        }
        check(started == "ok", "fallback WebView opens while the app is visible", started)
        if (started != "ok") return
        check(fallback("load:not-an-id").startsWith("error"), "a bad video id is refused")
        check(fallback("load:dQw4w9WgXcQ") == "ok", "Load navigates to the (fake) watch page")
        check(waitFor(10_000) { field(fallback("state"), "state") == "Paused" }, "the page's first report arrives through the bridge", fallback("state"))
        val view = onMain { FallbackPlayer.viewForTest() }!!
        check(onMain { view.url } == "https://music.youtube.com/watch?v=dQw4w9WgXcQ", "watch URL", onMain { view.url } ?: "")
        check(waitFor(5_000) { report("main") == "object" }, "the page gets the `unrecorded` channel", report("main") ?: "-")
        check(waitFor(5_000) { report("frame") != null } && report("frame") == "undefined", "a www.youtube.com frame does not", report("frame") ?: "-")
        check(field(fallback("state"), "badShape").toInt() >= 1, "a malformed page message is dropped by the desktop parser", fallback("state"))
        check(!nativeInjectMessage("https://evil.example", true, STATE_PLAYING), "a message from another origin is dropped")
        check(!nativeInjectMessage(FallbackPlayer.ORIGIN, false, STATE_PLAYING), "a message from a subframe is dropped")

        fallback("play")
        check(waitFor(5_000) { field(fallback("state"), "state") == "Playing" }, "Play: the page plays", fallback("state"))
        check(waitFor(5_000) { field(fallback("state"), "pos").toLong() >= 500 }, "position advances", fallback("state"))
        check(field(fallback("state"), "dur") == "200000", "duration from the page", fallback("state"))
        fallback("seek", 30_000)
        check(waitFor(5_000) { field(fallback("state"), "pos").toLong() >= 30_000 }, "Seek", fallback("state"))
        fallback("volume", 50)
        check(waitFor(5_000) { js(view, "__selftest.st.vol") == "0.125" }, "SetVolume reaches video.volume (cubic)", js(view, "__selftest.st.vol"))
        js(view, "__selftest.setAd(true)")
        check(waitFor(5_000) { field(fallback("state"), "ad") == "1" }, "an ad is reported (free accounts play YouTube's ads)", fallback("state"))
        js(view, "__selftest.setAd(false)")
        check(waitFor(5_000) { field(fallback("state"), "ad") == "0" }, "and its end", fallback("state"))

        js(view, "location.href = 'https://evil.example/x'")
        SystemClock.sleep(1000)
        js(view, "location.href = 'https://www.youtube.com/watch?v=dQw4w9WgXcQ'")
        SystemClock.sleep(1000)
        check(onMain { view.url } == "https://music.youtube.com/watch?v=dQw4w9WgXcQ", "the page can't navigate off music.youtube.com", onMain { view.url } ?: "")
        check(!sawHost("evil.example"), "the page's off-list requests never reach the network layer")

        // Foreground only: Home pauses it; Play from the background is refused.
        targetContext.startActivity(Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        check(waitFor(10_000) { field(fallback("state"), "state") == "Paused" }, "going to the background pauses the fallback", fallback("state"))
        fallback("play")
        SystemClock.sleep(1500)
        check(field(fallback("state"), "state") == "Paused", "Play in the background is refused", fallback("state"))
        val pausedInPage = js(view, "__selftest.st.paused")
        check(pausedInPage == "true" || pausedInPage == "null", "the page itself is paused", pausedInPage)

        targetContext.startActivity(Intent(targetContext, WebTestHostActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT))
        waitForIdleSync()
        SystemClock.sleep(1000)
        check(field(fallback("state"), "state") == "Paused", "back on screen nothing resumes by itself", fallback("state"))
        fallback("play")
        check(waitFor(5_000) { field(fallback("state"), "state") == "Playing" }, "Play works again in the foreground", fallback("state"))
        fallback("stop")
        check(field(fallback("state"), "state") == "Idle", "Stop", fallback("state"))
        fallback("destroy")
        check(waitFor(5_000) { onMain { FallbackPlayer.viewForTest() } == null }, "the backend going away closes the WebView")
    }

    // --- Sign-out ---

    private fun testWipe() {
        check(onMain { CookieManager.getInstance().hasCookies() }, "before the wipe the profile holds cookies")
        onMain { CookieManager.getInstance().flush(); true }
        val before = profileFilesHolding("selftest-fake-".toByteArray())
        check(before.isNotEmpty(), "and its files hold the made-up session (the scan below can see it)", before.joinToString(", "))
        val result = nativeWipe()
        check(result == "ok", "DeleteLoginProfile wipes the WebView profile", result)
        check(!onMain { CookieManager.getInstance().hasCookies() }, "no cookies left")
        // The running Chromium reopens empty stores (GPUCache, Local Storage) right after the
        // delete, so the check is on content: no file of the profile holds a made-up session value.
        val holders = profileFilesHolding("selftest-fake-".toByteArray())
        check(holders.isEmpty(), "no file under app_webview/ or cache/WebView holds the session", holders.joinToString(", "))
        check(!File(targetContext.dataDir, "app_webview/Default/Cookies").exists(), "the cookie database is deleted")
    }

    /** Files of the WebView profile whose bytes contain `marker` (names only, for the report). */
    private fun profileFilesHolding(marker: ByteArray): List<String> {
        val roots = listOf(File(targetContext.dataDir, "app_webview"), File(targetContext.cacheDir, "WebView"))
        return roots.flatMap { root -> root.walkTopDown().filter { it.isFile }.toList() }
            .filter { f -> runCatching { contains(f.readBytes(), marker) }.getOrDefault(false) }
            .map { it.relativeTo(targetContext.dataDir).path }
    }

    private fun contains(haystack: ByteArray, needle: ByteArray): Boolean {
        outer@ for (i in 0..haystack.size - needle.size) {
            for (j in needle.indices) if (haystack[i + j] != needle[j]) continue@outer
            return true
        }
        return false
    }

    private fun testSignInAfterWipe() {
        seen.clear()
        nativeStartLogin(false, false)
        val activity = waitForLoginPage("/ServiceLogin")
        check(activity != null, "a new sign-in works after the wipe")
        activity?.let { a -> runOnMainSync { a.finish() } }
        val result = awaitLogin()
        check(result.contains("ancel"), "and can be cancelled", result)
    }

    private companion object {
        const val TAG = "ytm.webtest"
        const val STATE_PLAYING = """{"type":"state","state":"playing","positionMs":1,"durationMs":1,"ad":false,"videoId":"dQw4w9WgXcQ"}"""

        @JvmStatic external fun nativeStartLogin(addAccount: Boolean, cookiesFile: Boolean)
        @JvmStatic external fun nativeStopLogin()
        @JvmStatic external fun nativeAwaitLogin(timeoutMs: Long, scratchDir: String): String
        @JvmStatic external fun nativeWipe(): String
        @JvmStatic external fun nativeFallback(command: String, arg: Long): String
        @JvmStatic external fun nativeInjectMessage(origin: String, mainFrame: Boolean, json: String): Boolean
    }
}
