package com.unsignedhub.unrecorded

import android.app.Service
import android.content.Intent
import android.os.Binder
import android.os.IBinder
import android.os.Parcel
import android.util.Log

/**
 * The JS sandbox (ROADMAP 14.1.6, ADR-0255, ADR-0337): YouTube's player JavaScript runs here, in
 * an `isolatedProcess` (`:jsbox`, its own random UID, no permissions, no app files) forked from
 * the app zygote, which preloaded libytm_jsbox.so (JsBoxZygotePreload).
 *
 * One transaction, [ATTACH]: the engine's half of a socketpair arrives as a file descriptor. The
 * native side installs the seccomp baseline and serves the shared JSON-lines loop on it; when the
 * engine closes its end (idle unbind, overrun, shutdown) the process exits. One socket per
 * process: AndroidHost binds every box under a new instance name, so each is a fresh process.
 */
class JsBoxService : Service() {
    private val binder = object : Binder() {
        override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
            if (code != ATTACH) return super.onTransact(code, data, reply, flags)
            data.enforceInterface(DESCRIPTOR)
            // Not exported, so only the app (or the system) can bind; refuse anyone else anyway.
            val caller = getCallingUid()
            val status = if (caller != applicationInfo.uid) {
                Log.w(TAG, "attach from uid $caller refused")
                ATTACH_REFUSED
            } else {
                val pfd = data.readFileDescriptor()
                if (pfd == null) ATTACH_REFUSED else attach(pfd.detachFd())
            }
            reply?.writeNoException()
            reply?.writeInt(status)
            return true
        }
    }

    private fun attach(fd: Int): Int = try {
        loadLibrary()
        nativeAttach(fd, applicationInfo.dataDir ?: "")
    } catch (e: Throwable) {
        Log.e(TAG, "attach failed: ${e.javaClass.simpleName}")
        ATTACH_FAILED
    }

    override fun onBind(intent: Intent?): IBinder = binder

    companion object {
        private const val TAG = "ytm.jsbox"

        /** The binder interface token; AndroidHost writes it. */
        const val DESCRIPTOR = "com.unsignedhub.unrecorded.JsBox"
        /** Transaction: one file descriptor in; an ATTACH_* status out. */
        const val ATTACH = IBinder.FIRST_CALL_TRANSACTION

        // Shared with jsbox/Android/JsBoxJni.cpp and AndroidHostJni.cpp.
        const val ATTACH_OK = 0
        const val ATTACH_NO_FILTER = 1
        const val ATTACH_REFUSED = 2
        const val ATTACH_FAILED = 3

        @Volatile private var loaded = false

        /** Idempotent; the app zygote usually did it already. */
        fun loadLibrary() {
            if (loaded) return
            synchronized(this) {
                if (!loaded) {
                    System.loadLibrary("ytm_jsbox")
                    loaded = true
                }
            }
        }

        @JvmStatic private external fun nativeAttach(fd: Int, dataDir: String): Int
    }
}
