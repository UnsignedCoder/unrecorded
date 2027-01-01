package com.unsignedhub.unrecorded

import android.content.Context
import android.content.pm.ApplicationInfo
import android.net.Uri
import android.webkit.WebResourceResponse
import java.io.ByteArrayInputStream

/**
 * The JNI face of the two WebViews (ROADMAP 14.4, ADR-0258, ADR-0347, ADR-0349): the shared C++
 * policy (navigation and request allowlists, the fallback controller script), the sign-in broker
 * (PlatformLogin) and the fallback player's host (FallbackViewHost). The natives are bound by
 * RegisterNatives in JNI_OnLoad (app/android/native/WebJni.cpp); the @JvmStatic upcalls are what the
 * engine calls. Cookie values cross here as arguments only: never stored in a field, never logged.
 */
object WebBridge {
    @Volatile
    private var app: Context? = null

    /** EngineHost.initialise calls this once the library is loaded. */
    fun onLibraryLoaded(context: Context) {
        app = context.applicationContext
    }

    fun context(): Context? = app

    // --- Policy (shared C++) ---

    /** Sign-in navigations: https Google/YouTube hosts only (IsAllowedLoginNavigation). */
    fun isAllowedLoginNavigation(url: String): Boolean = nativeLoginNavigation(url)
    /** Sub-resources of both WebViews: the desktop fallback's host list (FallbackProtocol::IsAllowedRequest). */
    fun isAllowedRequest(url: String): Boolean = nativeAllowedRequest(url)
    /** Fallback top-level navigations: music.youtube.com and its consent/sign-in pages. */
    fun isAllowedFallbackNavigation(url: String): Boolean = nativeFallbackNavigation(url)
    /** The desktop's controller script (FallbackProtocol::ControllerScript). */
    fun controllerScript(): String = nativeControllerScript()

    /** An empty 403 for anything the allowlists refuse: the WebView never fetches it. */
    fun blockedResponse(): WebResourceResponse =
        WebResourceResponse("text/plain", "utf-8", 403, "Blocked", emptyMap(), ByteArrayInputStream(ByteArray(0)))

    // --- Test hook (debug builds only, ADR-0348) ---

    /**
     * Debug builds only: the self-test instrumentation, running in this process, serves its local
     * fake pages for allowlisted URLs (so no test ever loads live Google). It is consulted only
     * after the allowlists passed, and ignored unless the APK is debuggable. Nothing outside the
     * process can set it (no intent, no exported component).
     */
    @Volatile
    var testResponder: ((Uri) -> WebResourceResponse?)? = null

    /** The test responder's answer, or null (load normally) in release builds and outside tests. */
    fun testResponse(url: Uri): WebResourceResponse? {
        val responder = testResponder ?: return null
        val context = app ?: return null
        if (context.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE == 0) return null
        return responder(url)
    }

    // --- Sign-in (PlatformLogin) ---

    /** Delivery results (WebJni.cpp DeliveryCode). */
    const val DELIVERED = 0
    const val NO_SESSION = 1
    const val REFUSED = 2
    const val NOT_A_COOKIE_FILE = 3

    const val MODE_WEBVIEW = 0
    const val MODE_ADD_ACCOUNT = 1
    const val MODE_COOKIES_FILE = 2

    fun isLoginWaiting(): Boolean = nativeLoginWaiting()
    fun loginMode(): Int = nativeLoginMode()
    fun deliverCookieHeader(header: String): Int = nativeDeliverCookieHeader(header)
    /** The bytes are wiped by the caller right after. */
    fun deliverCookiesFile(content: ByteArray): Int = nativeDeliverCookiesFile(content)
    fun cancelLogin() = nativeCancelLogin()

    // --- Fallback player (FallbackViewHost) ---

    fun setFallbackForeground(foreground: Boolean) = nativeSetForeground(foreground)
    fun setFallbackViewAvailable(available: Boolean) = nativeSetViewAvailable(available)
    fun onFallbackPageMessage(origin: String, mainFrame: Boolean, json: String): Boolean = nativeOnPageMessage(origin, mainFrame, json)

    // --- Upcalls from the engine (any thread) ---

    @JvmStatic
    fun launchLogin(mode: Int): Boolean = LoginActivity.launch(mode)

    @JvmStatic
    fun wipeProfile(): Boolean = WebProfile.wipe()

    /** The engine stopped waiting (sign-out, timeout): close the sign-in screen if it is open. */
    @JvmStatic
    fun closeLogin() = LoginActivity.closeIfOpen()

    @JvmStatic
    fun fallbackOpen(): Int = FallbackPlayer.open()

    @JvmStatic
    fun fallbackNavigate(url: String) = FallbackPlayer.navigate(url)

    @JvmStatic
    fun fallbackPost(json: String) = FallbackPlayer.post(json)

    @JvmStatic
    fun fallbackClose() = FallbackPlayer.close()

    @JvmStatic private external fun nativeLoginNavigation(url: String): Boolean
    @JvmStatic private external fun nativeAllowedRequest(url: String): Boolean
    @JvmStatic private external fun nativeFallbackNavigation(url: String): Boolean
    @JvmStatic private external fun nativeControllerScript(): String
    @JvmStatic private external fun nativeLoginWaiting(): Boolean
    @JvmStatic private external fun nativeLoginMode(): Int
    @JvmStatic private external fun nativeDeliverCookieHeader(header: String): Int
    @JvmStatic private external fun nativeDeliverCookiesFile(content: ByteArray): Int
    @JvmStatic private external fun nativeCancelLogin()
    @JvmStatic private external fun nativeSetForeground(foreground: Boolean)
    @JvmStatic private external fun nativeSetViewAvailable(available: Boolean)
    @JvmStatic private external fun nativeOnPageMessage(origin: String, mainFrame: Boolean, json: String): Boolean
}
