package com.unsignedhub.unrecorded

import android.annotation.SuppressLint
import android.net.Uri
import android.os.Message
import android.webkit.CookieManager
import android.webkit.GeolocationPermissions
import android.webkit.PermissionRequest
import android.webkit.ValueCallback
import android.webkit.WebChromeClient
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebSettings
import android.webkit.WebView

/**
 * The settings both WebViews share (docs/PLATFORM_ANDROID.md "Login, fallback and cookies",
 * ADR-0258): JavaScript on (Google's sign-in and YouTube's player need it), every file and content
 * access off, Safe Browsing on, no mixed content, no popups, no third-party cookies, no geolocation,
 * no permission grants, no file chooser. No addJavascriptInterface, ever.
 */
object WebLockdown {
    @SuppressLint("SetJavaScriptEnabled")
    fun apply(view: WebView) {
        val s = view.settings
        s.javaScriptEnabled = true
        s.allowFileAccess = false
        s.allowContentAccess = false
        @Suppress("DEPRECATION")
        s.allowFileAccessFromFileURLs = false
        @Suppress("DEPRECATION")
        s.allowUniversalAccessFromFileURLs = false
        s.safeBrowsingEnabled = true
        s.mixedContentMode = WebSettings.MIXED_CONTENT_NEVER_ALLOW
        s.setSupportMultipleWindows(false)
        s.javaScriptCanOpenWindowsAutomatically = false
        s.setGeolocationEnabled(false)
        s.domStorageEnabled = true // Google's sign-in and YouTube need localStorage
        @Suppress("DEPRECATION")
        s.saveFormData = false
        val cookies = CookieManager.getInstance()
        cookies.setAcceptCookie(true)
        cookies.setAcceptThirdPartyCookies(view, false)
        view.webChromeClient = DenyingChromeClient()
        view.setDownloadListener { _, _, _, _, _ -> } // downloads go nowhere
    }

    /**
     * The request gate for both WebViews: a main-frame request must pass the navigation allowlist,
     * a sub-resource the request allowlist; anything else gets an empty 403 and never leaves.
     */
    fun intercept(request: WebResourceRequest, allowNavigation: (String) -> Boolean): WebResourceResponse? {
        val url = request.url.toString()
        val allowed = if (request.isForMainFrame) allowNavigation(url) else WebBridge.isAllowedRequest(url)
        if (!allowed) {
            WebDiagnostics.blocked(request.url)
            return WebBridge.blockedResponse()
        }
        return WebBridge.testResponse(request.url)
    }

    /** Denies every permission, popup and file chooser. */
    private class DenyingChromeClient : WebChromeClient() {
        override fun onPermissionRequest(request: PermissionRequest) = request.deny()
        override fun onGeolocationPermissionsShowPrompt(origin: String?, callback: GeolocationPermissions.Callback) =
            callback.invoke(origin, false, false)
        override fun onCreateWindow(view: WebView?, isDialog: Boolean, isUserGesture: Boolean, resultMsg: Message?) = false
        override fun onShowFileChooser(view: WebView?, callback: ValueCallback<Array<Uri>>?, params: FileChooserParams?): Boolean {
            callback?.onReceiveValue(null)
            return true
        }
    }
}

/**
 * Counts of what the allowlists blocked, for the self-test and the 14.4.0 spike report. Hosts only,
 * never paths or queries; kept in memory for debug builds only.
 */
object WebDiagnostics {
    private val hosts = LinkedHashSet<String>()
    @Volatile
    var debug = false

    fun blocked(url: Uri) {
        if (!debug) return
        synchronized(hosts) { hosts.add(url.host ?: url.scheme ?: "?") }
    }

    fun blockedHosts(): List<String> = synchronized(hosts) { hosts.toList() }
    fun clear() = synchronized(hosts) { hosts.clear() }
}
