package com.unsignedhub.unrecorded

import android.app.ZygotePreload
import android.content.pm.ApplicationInfo
import android.util.Log

/**
 * Runs once in the app zygote (`useAppZygote`, ADR-0255): loads libytm_jsbox.so (QuickJS and the
 * loop) there, so every `:jsbox` process forked from it starts with the library mapped and its
 * natives bound. Nothing else is preloaded; a failure here only means the service loads it itself.
 */
class JsBoxZygotePreload : ZygotePreload {
    override fun doPreload(appInfo: ApplicationInfo) {
        try {
            JsBoxService.loadLibrary()
        } catch (e: Throwable) {
            Log.w("ytm.jsbox", "zygote preload failed: ${e.javaClass.simpleName}")
        }
    }
}
