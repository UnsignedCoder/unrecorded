package com.unsignedhub.unrecorded

import android.app.Activity
import android.graphics.Bitmap
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.View
import android.view.ViewGroup
import android.webkit.CookieManager
import android.webkit.RenderProcessGoneDetail
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import android.webkit.WebViewClient
import androidx.webkit.JavaScriptReplyProxy
import androidx.webkit.ScriptHandler
import androidx.webkit.WebMessageCompat
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import java.lang.ref.WeakReference
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * The fallback player's WebView (ROADMAP 14.4.4, ADR-0258, ADR-0349): YouTube Music's own player,
 * for tracks the native path can't play and for free accounts (with YouTube's ads). It lives in the
 * visible activity only, 1x1 and out of the way, and pauses when the app goes to the background:
 * free-tier YouTube doesn't play in the background either (ADR-0008).
 *
 * The bridge is androidx.webkit's, limited to https://music.youtube.com: the desktop's controller
 * script through addDocumentStartJavaScript, and its messages through addWebMessageListener
 * ("unrecorded"). No addJavascriptInterface. Every message goes to FallbackViewHost::OnPageMessage,
 * which checks the frame and origin again and parses it with the desktop's strict parser.
 *
 * The engine calls open/navigate/post/close from its threads; all WebView work hops to the main thread.
 */
object FallbackPlayer {
    private const val TAG = "ytm.fallback"
    const val ORIGIN = "https://music.youtube.com"
    /** open()'s answers (WebJni maps them to FallbackViewOpen). */
    const val OPEN_OK = 0
    const val OPEN_UNAVAILABLE = 1
    const val OPEN_OUTDATED = 2
    private val main = Handler(Looper.getMainLooper())

    @Volatile
    private var activity: WeakReference<Activity>? = null
    @Volatile
    private var visible = false
    private var view: WebView? = null
    private var script: ScriptHandler? = null
    /** The latest main-frame reply channel (reset on every navigation). */
    private var reply: JavaScriptReplyProxy? = null

    // --- Activity side (main thread) ---

    /** The hosting activity was created (MainActivity, or the self-test's host). */
    fun attach(host: Activity) {
        activity = WeakReference(host)
        WebBridge.setFallbackViewAvailable(true)
    }

    /** onStart / onStop. Going to the background pauses the page (the engine sends pause first). */
    fun setVisible(host: Activity, isVisible: Boolean) {
        if (activity?.get() !== host) return
        visible = isVisible
        WebBridge.setFallbackForeground(isVisible)
        // After the pause command the engine just queued: the WebView stops its timers too.
        main.post { if (isVisible) view?.onResume() else view?.onPause() }
    }

    /** onDestroy: the WebView goes with its activity. */
    fun detach(host: Activity) {
        if (activity?.get() !== host) return
        WebBridge.setFallbackForeground(false)
        WebBridge.setFallbackViewAvailable(false)
        destroyView()
        activity = null
        visible = false
    }

    /** The activity on screen, if any (the sign-in screen opens on top of it). */
    fun visibleActivity(): Activity? = if (visible) activity?.get() else null

    /** The WebView, for the self-test (debug builds). */
    internal fun viewForTest(): WebView? = view

    // --- Engine side (any thread) ---

    fun open(): Int = onMain(OPEN_UNAVAILABLE) {
        if (view != null) return@onMain OPEN_OK
        val host = activity?.get()
        if (host == null || !visible) return@onMain OPEN_UNAVAILABLE
        if (!WebViewFeature.isFeatureSupported(WebViewFeature.DOCUMENT_START_SCRIPT) ||
            !WebViewFeature.isFeatureSupported(WebViewFeature.WEB_MESSAGE_LISTENER)) {
            Log.w(TAG, "this WebView lacks document-start scripts or web message listeners; no fallback player")
            return@onMain OPEN_OUTDATED
        }
        val created = WebView(host)
        WebLockdown.apply(created)
        created.settings.mediaPlaybackRequiresUserGesture = false
        created.webViewClient = Client()
        val origins = setOf(ORIGIN)
        script = WebViewCompat.addDocumentStartJavaScript(created, WebBridge.controllerScript(), origins)
        WebViewCompat.addWebMessageListener(created, "unrecorded", origins) { _: WebView, message: WebMessageCompat, sourceOrigin: Uri, isMainFrame: Boolean, proxy: JavaScriptReplyProxy ->
            val origin = sourceOrigin.toString()
            if (isMainFrame && origin == ORIGIN) reply = proxy
            WebBridge.onFallbackPageMessage(origin, isMainFrame, message.data ?: "")
        }
        val cookies = CookieManager.getInstance()
        cookies.setAcceptThirdPartyCookies(created, false)
        if (cookies.getCookie(ORIGIN)?.contains("SOCS=") != true) {
            cookies.setCookie(ORIGIN, "SOCS=CAI; Domain=.youtube.com; Path=/; Secure; SameSite=Lax")
        }
        created.visibility = View.VISIBLE
        created.alpha = 0f
        host.addContentView(created, ViewGroup.LayoutParams(1, 1))
        view = created
        Log.i(TAG, "fallback WebView ready")
        OPEN_OK
    }

    fun navigate(url: String) {
        main.post {
            val v = view ?: return@post
            if (!WebBridge.isAllowedFallbackNavigation(url)) return@post
            reply = null
            v.loadUrl(url)
        }
    }

    /** A command for the controller script (JSON built by the engine). Dropped if no page listens yet. */
    fun post(json: String) {
        main.post { reply?.postMessage(json) }
    }

    fun close() {
        main.post { destroyView() }
    }

    /** Synchronous close, for the sign-out wipe (main thread). */
    internal fun destroyView() {
        val v = view ?: return
        view = null
        reply = null
        script?.remove()
        script = null
        v.loadUrl("about:blank")
        (v.parent as? ViewGroup)?.removeView(v)
        v.destroy()
    }

    private class Client : WebViewClient() {
        override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean {
            if (!request.isForMainFrame) return false
            if (WebBridge.isAllowedFallbackNavigation(request.url.toString())) return false
            WebDiagnostics.blocked(request.url)
            return true
        }

        override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): WebResourceResponse? =
            WebLockdown.intercept(request) { WebBridge.isAllowedFallbackNavigation(it) }

        override fun onPageStarted(view: WebView, url: String, favicon: Bitmap?) {
            reply = null
        }

        override fun onRenderProcessGone(view: WebView, detail: RenderProcessGoneDetail): Boolean {
            Log.w(TAG, "fallback renderer gone")
            if (FallbackPlayer.view === view) {
                FallbackPlayer.view = null
                reply = null
                script = null
                (view.parent as? ViewGroup)?.removeView(view)
                view.destroy()
            }
            return true
        }
    }

    /** Runs [block] on the main thread and waits for it (at most 5 s); [fallback] on a timeout. */
    private fun <T> onMain(fallback: T, block: () -> T): T {
        if (Looper.myLooper() == Looper.getMainLooper()) return block()
        var result = fallback
        val done = CountDownLatch(1)
        main.post {
            try {
                result = block()
            } finally {
                done.countDown()
            }
        }
        return if (done.await(5, TimeUnit.SECONDS)) result else fallback
    }
}
