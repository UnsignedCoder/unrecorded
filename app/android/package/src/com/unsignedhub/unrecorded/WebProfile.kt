package com.unsignedhub.unrecorded

import android.os.Handler
import android.os.Looper
import android.util.Log
import android.webkit.CookieManager
import android.webkit.WebStorage
import android.webkit.WebView
import android.webkit.WebViewDatabase
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * Sign-out's wipe of the WebView profile both WebViews share (ROADMAP 14.4.1, ADR-0258): cookies,
 * DOM storage, HTTP cache, form and auth data, and the `app_webview/` directory. PlatformLogin's
 * profile wiper; the engine deletes cookies.bin itself.
 */
object WebProfile {
    private const val TAG = "ytm.webprofile"

    /** Blocks the calling (engine) thread at most 15 s; true if the cookies are gone and `app_webview/` is deleted. */
    fun wipe(): Boolean {
        val context = WebBridge.context() ?: return false
        var cookiesGone = false
        val done = CountDownLatch(1)
        val work = Runnable {
            try {
                FallbackPlayer.destroyView() // nothing may hold the profile open
                LoginActivity.current?.get()?.finish()
                val cookies = CookieManager.getInstance()
                cookies.removeAllCookies { _ ->
                    cookies.flush()
                    WebStorage.getInstance().deleteAllData()
                    val db = WebViewDatabase.getInstance(context)
                    @Suppress("DEPRECATION")
                    db.clearFormData()
                    db.clearHttpAuthUsernamePassword()
                    // clearCache is per-process but needs a WebView to call it on.
                    val scratch = WebView(context)
                    scratch.clearCache(true)
                    scratch.destroy()
                    cookiesGone = !cookies.hasCookies()
                    done.countDown()
                }
            } catch (e: Exception) {
                Log.w(TAG, "wipe failed: ${e.javaClass.simpleName}")
                done.countDown()
            }
        }
        if (Looper.myLooper() == Looper.getMainLooper()) {
            Log.w(TAG, "wipe called on the main thread; it would wait on itself")
            return false
        }
        Handler(Looper.getMainLooper()).post(work)
        if (!done.await(15, TimeUnit.SECONDS)) {
            Log.w(TAG, "wipe timed out")
            return false
        }
        // The files themselves: Chromium's cookie database, Local Storage, IndexedDB, the cache.
        // Chromium may still be closing files it had open, so retry like the desktop does
        // (RemoveProfileDirectory: 20 x 250 ms).
        val dirs = listOf(File(context.dataDir, "app_webview"), File(context.cacheDir, "WebView"))
        var filesGone = false
        for (attempt in 0 until 20) {
            filesGone = dirs.all { !it.exists() || it.deleteRecursively() }
            if (filesGone) break
            Thread.sleep(250)
        }
        if (!filesGone) {
            // File names only (no contents): which store survived, for the log.
            val left = dirs.flatMap { d -> d.walkTopDown().filter { it.isFile }.map { it.relativeTo(context.dataDir).path }.toList() }
            Log.w(TAG, "left after the wipe: ${left.take(20).joinToString(", ")}")
        }
        Log.i(TAG, "WebView profile wiped (cookies=${if (cookiesGone) "gone" else "left"}, files=${if (filesGone) "gone" else "left"})")
        return cookiesGone && filesGone
    }
}
