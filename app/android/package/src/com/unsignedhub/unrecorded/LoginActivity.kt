package com.unsignedhub.unrecorded

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.webkit.CookieManager
import android.webkit.RenderProcessGoneDetail
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import android.window.OnBackInvokedDispatcher
import java.io.InputStream
import java.lang.ref.WeakReference

/**
 * Google's sign-in in a WebView (ROADMAP 14.4.1, ADR-0258, ADR-0347), and the cookies.txt picker
 * (14.4.3). Not exported: only the engine opens it, through PlatformLogin's launcher, and it shows
 * nothing unless a sign-in is waiting. The mode comes from the engine (never from the intent).
 *
 * The user types their own credentials into Google's page; the app only reads the resulting
 * music.youtube.com session cookies (CookieManager) and hands them to the engine over JNI, which
 * seals them in cookies.bin (CredentialStore). FLAG_SECURE keeps the page out of screenshots and the
 * recents thumbnail; touches are dropped while another window covers this one.
 */
class LoginActivity : Activity() {
    internal var webView: WebView? = null
        private set
    private var delivered = false
    private var mode = WebBridge.MODE_WEBVIEW

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setFlags(WindowManager.LayoutParams.FLAG_SECURE, WindowManager.LayoutParams.FLAG_SECURE)
        if (!WebBridge.isLoginWaiting()) {
            Log.w(TAG, "opened with no sign-in waiting; closing")
            delivered = true // nothing to cancel
            finish()
            return
        }
        current = WeakReference(this)
        mode = WebBridge.loginMode()
        if (Build.VERSION.SDK_INT >= 33) {
            onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT) { goBack() }
        }
        if (mode == WebBridge.MODE_COOKIES_FILE) {
            setContentView(buildFrame(withWebView = false))
            openPicker()
        } else {
            setContentView(buildFrame(withWebView = true))
            startSignIn()
        }
    }

    private fun buildFrame(withWebView: Boolean): View {
        val root = LinearLayout(this)
        root.orientation = LinearLayout.VERTICAL
        root.filterTouchesWhenObscured = true // tapjacking (PLATFORM_ANDROID.md)
        val bar = LinearLayout(this)
        bar.orientation = LinearLayout.HORIZONTAL
        bar.gravity = Gravity.CENTER_VERTICAL
        val cancel = Button(this)
        cancel.text = getString(android.R.string.cancel)
        cancel.setOnClickListener { finish() }
        val title = TextView(this)
        title.text = if (withWebView) "Sign in to YouTube Music" else "Import cookies.txt"
        title.setPadding(24, 0, 24, 0)
        val weight = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        bar.addView(cancel)
        bar.addView(title, weight)
        if (withWebView) {
            val import = Button(this)
            import.text = "cookies.txt"
            import.contentDescription = "Import cookies.txt"
            import.setOnClickListener { openPicker() }
            bar.addView(import)
        }
        root.addView(bar, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        if (withWebView) {
            val view = WebView(this)
            webView = view
            root.addView(view, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        }
        return root
    }

    private fun startSignIn() {
        val view = webView ?: return
        WebLockdown.apply(view)
        view.webViewClient = SignInClient()
        // Google's consent interstitial is skipped the same way the desktop does (SOCS=CAI: the
        // essential-cookies-only choice), unless the user already made one.
        val cookies = CookieManager.getInstance()
        if (cookies.getCookie("https://www.youtube.com")?.contains("SOCS=") != true) {
            cookies.setCookie("https://www.youtube.com", "SOCS=CAI; Domain=.youtube.com; Path=/; Secure; SameSite=Lax")
        }
        view.loadUrl(if (mode == WebBridge.MODE_ADD_ACCOUNT) ADD_ACCOUNT_URL else SIGN_IN_URL)
    }

    /** On music.youtube.com: hand the session to the engine once it holds one. */
    private fun tryDeliver(url: String) {
        if (delivered || Uri.parse(url).host != "music.youtube.com") return
        val code = WebBridge.deliverCookieHeader(CookieManager.getInstance().getCookie("https://music.youtube.com") ?: "")
        when (code) {
            WebBridge.DELIVERED -> {
                Log.i(TAG, "signed in; session handed to the engine")
                delivered = true
                finish()
            }
            WebBridge.NO_SESSION -> Log.i(TAG, "on YouTube Music, not signed in yet")
            else -> {
                Log.w(TAG, "the engine no longer waits for this sign-in")
                delivered = true
                finish()
            }
        }
    }

    private inner class SignInClient : WebViewClient() {
        override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean {
            if (!request.isForMainFrame) return false
            val url = request.url.toString()
            if (WebBridge.isAllowedLoginNavigation(url)) return false
            WebDiagnostics.blocked(request.url)
            Log.i(TAG, "blocked a navigation off the sign-in hosts")
            return true // opens nowhere, not even the browser
        }

        override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): WebResourceResponse? =
            WebLockdown.intercept(request) { WebBridge.isAllowedLoginNavigation(it) }

        override fun onPageStarted(view: WebView, url: String, favicon: Bitmap?) {
            if (url.contains("disallowed_useragent")) {
                // Google refused this WebView (the 14.4.0 spike's question). Reported, never bypassed.
                sawDisallowedUserAgent = true
                Log.w(TAG, "Google refused the WebView's user agent")
            }
        }

        override fun onPageFinished(view: WebView, url: String) = tryDeliver(url)

        override fun onRenderProcessGone(view: WebView, detail: RenderProcessGoneDetail): Boolean {
            Log.w(TAG, "WebView renderer gone; sign-in cancelled")
            webView = null
            view.destroy()
            finish()
            return true
        }
    }

    // --- cookies.txt (14.4.3): ACTION_OPEN_DOCUMENT, read once in memory, the URI never kept ---

    private fun openPicker() {
        val pick = Intent(Intent.ACTION_OPEN_DOCUMENT)
        pick.addCategory(Intent.CATEGORY_OPENABLE)
        pick.type = "text/plain"
        try {
            @Suppress("DEPRECATION")
            startActivityForResult(pick, REQUEST_COOKIES_FILE)
        } catch (e: android.content.ActivityNotFoundException) {
            Toast.makeText(this, "No file picker on this device", Toast.LENGTH_LONG).show()
            if (mode == WebBridge.MODE_COOKIES_FILE) finish()
        }
    }

    @Deprecated("Activity result API of the platform Activity")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != REQUEST_COOKIES_FILE) return
        val uri = data?.data
        if (resultCode != RESULT_OK || uri == null) {
            if (mode == WebBridge.MODE_COOKIES_FILE) finish() // backed out of the picker
            return
        }
        // Read access only, for this one read: no takePersistableUriPermission, nothing stored.
        val bytes = readBounded(uri)
        if (bytes == null) {
            Toast.makeText(this, "That file couldn't be read", Toast.LENGTH_LONG).show()
            openPicker()
            return
        }
        val code = try {
            WebBridge.deliverCookiesFile(bytes)
        } finally {
            bytes.fill(0)
        }
        when (code) {
            WebBridge.DELIVERED -> {
                Log.i(TAG, "cookies.txt imported; session handed to the engine")
                delivered = true
                finish()
            }
            WebBridge.NO_SESSION, WebBridge.NOT_A_COOKIE_FILE -> {
                Toast.makeText(this, if (code == WebBridge.NO_SESSION) "That file has no signed-in YouTube session" else "That isn't a cookies.txt with YouTube cookies",
                    Toast.LENGTH_LONG).show()
                openPicker()
            }
            else -> {
                delivered = true
                finish()
            }
        }
    }

    /** At most MAX_FILE_BYTES + 1 bytes (one more tells the engine it is too large). Content URIs only. */
    private fun readBounded(uri: Uri): ByteArray? {
        if (uri.scheme != "content") return null
        return try {
            contentResolver.openInputStream(uri)?.use { input -> readAtMost(input, MAX_FILE_BYTES + 1) }
        } catch (e: Exception) {
            Log.w(TAG, "cookies.txt read failed: ${e.javaClass.simpleName}")
            null
        }
    }

    private fun goBack() {
        val view = webView
        if (view != null && view.canGoBack()) view.goBack() else finish()
    }

    @Deprecated("Back handling before API 33")
    override fun onBackPressed() = goBack()

    override fun onDestroy() {
        if (!delivered) WebBridge.cancelLogin()
        webView?.let {
            (it.parent as? ViewGroup)?.removeView(it)
            it.destroy()
        }
        webView = null
        if (current?.get() === this) current = null
        super.onDestroy()
    }

    companion object {
        private const val TAG = "ytm.login"
        private const val REQUEST_COOKIES_FILE = 41
        /** PlatformLogin::MaxCookiesFileBytes. */
        private const val MAX_FILE_BYTES = 1024 * 1024
        /** The desktop's start pages (engine/Private/Platform/Win/LoginWindow.cpp). */
        const val SIGN_IN_URL = "https://accounts.google.com/ServiceLogin?service=youtube&passive=true&continue=https%3A%2F%2Fmusic.youtube.com%2F"
        const val ADD_ACCOUNT_URL = "https://accounts.google.com/AddSession?service=youtube&continue=https%3A%2F%2Fmusic.youtube.com%2F"

        /** The open activity, for the self-test (debug builds). */
        @Volatile
        internal var current: WeakReference<LoginActivity>? = null

        /** Set when Google showed its "disallowed_useragent" page (the 14.4.0 spike reports it). */
        @Volatile
        var sawDisallowedUserAgent = false

        /** PlatformLogin's closer (engine login thread). */
        fun closeIfOpen() {
            android.os.Handler(android.os.Looper.getMainLooper()).post { current?.get()?.finish() }
        }

        /** PlatformLogin's launcher (engine login thread). */
        fun launch(mode: Int): Boolean {
            val host: Context = FallbackPlayer.visibleActivity() ?: WebBridge.context() ?: return false
            val intent = Intent(host, LoginActivity::class.java)
            if (host !is Activity) intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            return try {
                host.startActivity(intent)
                Log.i(TAG, "sign-in screen requested (mode $mode)")
                true
            } catch (e: Exception) {
                Log.w(TAG, "sign-in screen couldn't start: ${e.javaClass.simpleName}")
                false
            }
        }

        internal fun readAtMost(input: InputStream, limit: Int): ByteArray {
            val out = java.io.ByteArrayOutputStream()
            val buffer = ByteArray(16 * 1024)
            while (out.size() < limit) {
                val n = input.read(buffer, 0, minOf(buffer.size, limit - out.size()))
                if (n < 0) break
                out.write(buffer, 0, n)
            }
            buffer.fill(0)
            return out.toByteArray()
        }
    }
}
