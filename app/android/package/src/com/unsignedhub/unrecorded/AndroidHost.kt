package com.unsignedhub.unrecorded

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.ServiceConnection
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.Uri
import android.os.Build
import android.os.IBinder
import android.os.Parcel
import android.os.ParcelFileDescriptor
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyInfo
import android.security.keystore.KeyPermanentlyInvalidatedException
import android.security.keystore.KeyProperties
import android.security.keystore.StrongBoxUnavailableException
import android.util.Log
import java.io.File
import java.security.KeyStore
import java.security.UnrecoverableKeyException
import java.security.cert.X509Certificate
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import javax.crypto.AEADBadTagException
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.SecretKeyFactory
import javax.crypto.spec.GCMParameterSpec

/**
 * The Java half of the engine's IAndroidHost (ROADMAP 14.2.2, ADR-0251, ADR-0293). The native half
 * (app/android/native/AndroidHostJni.cpp) calls these static methods from any engine thread; its
 * natives are bound with RegisterNatives. Results cross JNI in small fixed shapes (a status byte
 * first) so no Java exception ever reaches native code.
 *
 * Secrets: seal/open see plaintext and never log arguments or results.
 */
object AndroidHost {
    private const val TAG = "ytm.host"

    // Status bytes, shared with AndroidHostJni.cpp.
    const val STATUS_OK = 0
    const val STATUS_NOT_FOUND = 1   // key missing or permanently invalidated: the blob is lost
    const val STATUS_CRYPTO = 2      // GCM tag mismatch
    const val STATUS_DEVICE = 3      // Keystore busy or failing: transient
    const val STATUS_INVALID = 4     // bad argument

    // HostKeyLevel values.
    private const val LEVEL_SOFTWARE = 0
    private const val LEVEL_TEE = 1
    private const val LEVEL_STRONGBOX = 2

    // currentNetwork() bits.
    const val NET_ONLINE = 1
    const val NET_VALIDATED = 2
    const val NET_UNMETERED = 4
    const val NET_DATA_SAVER = 8

    private const val KEYSTORE = "AndroidKeyStore"
    private const val GCM_IV_BYTES = 12
    private const val GCM_TAG_BITS = 128

    private lateinit var app: Context
    private val keyLock = Any()
    @Volatile private var started = false

    private var libraryLoaded = false
    private var watching = false

    /** The main process keeps the context here; the network callbacks start once the library is loaded too. */
    fun start(context: Context) {
        synchronized(this) {
            if (started) return
            app = context.applicationContext
            started = true
            installJsBoxSolver(app)
            maybeWatch()
        }
    }

    /**
     * EngineHost, once libytm_engine.so is loaded and nativeNetworkChanged is bound. The network
     * callbacks fire at once on registration, so they can't start before the load. Either order works.
     */
    fun onLibraryLoaded() {
        synchronized(this) {
            libraryLoaded = true
            maybeWatch()
        }
    }

    private fun maybeWatch() {
        if (watching || !started || !libraryLoaded) return
        watchNetwork()
        watching = true
    }

    // --- Keystore -----------------------------------------------------------------------------

    /** Returns `[status][level][iv (12)][ciphertext + tag]`, or just `[status]` on failure. */
    @JvmStatic
    fun seal(alias: String, plaintext: ByteArray, aad: ByteArray): ByteArray {
        if (alias.isEmpty()) return byteArrayOf(STATUS_INVALID.toByte())
        return try {
            val key = synchronized(keyLock) { loadKey(alias) ?: createKey(alias) }
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.ENCRYPT_MODE, key)
            cipher.updateAAD(aad)
            val sealed = cipher.doFinal(plaintext)
            val iv = cipher.iv
            if (iv == null || iv.size != GCM_IV_BYTES) return byteArrayOf(STATUS_DEVICE.toByte())
            byteArrayOf(STATUS_OK.toByte(), keyLevel(key).toByte()) + iv + sealed
        } catch (e: Exception) {
            Log.w(TAG, "seal failed: ${e.javaClass.simpleName}")
            byteArrayOf(STATUS_DEVICE.toByte())
        }
    }

    /** Returns `[status][plaintext]`, or just `[status]` on failure. */
    @JvmStatic
    fun open(alias: String, iv: ByteArray, sealed: ByteArray, aad: ByteArray): ByteArray {
        if (alias.isEmpty() || iv.size != GCM_IV_BYTES) return byteArrayOf(STATUS_INVALID.toByte())
        return try {
            val key = synchronized(keyLock) { loadKey(alias) } ?: return byteArrayOf(STATUS_NOT_FOUND.toByte())
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(GCM_TAG_BITS, iv))
            cipher.updateAAD(aad)
            byteArrayOf(STATUS_OK.toByte()) + cipher.doFinal(sealed)
        } catch (e: KeyPermanentlyInvalidatedException) {
            byteArrayOf(STATUS_NOT_FOUND.toByte())
        } catch (e: UnrecoverableKeyException) {
            byteArrayOf(STATUS_NOT_FOUND.toByte())
        } catch (e: AEADBadTagException) {
            byteArrayOf(STATUS_CRYPTO.toByte())
        } catch (e: Exception) {
            Log.w(TAG, "open failed: ${e.javaClass.simpleName}")
            byteArrayOf(STATUS_DEVICE.toByte())
        }
    }

    /** Deletes the key; a missing key is success. */
    @JvmStatic
    fun deleteKey(alias: String): Int = try {
        synchronized(keyLock) {
            val store = KeyStore.getInstance(KEYSTORE).apply { load(null) }
            if (store.containsAlias(alias)) store.deleteEntry(alias)
        }
        STATUS_OK
    } catch (e: Exception) {
        Log.w(TAG, "deleteKey failed: ${e.javaClass.simpleName}")
        STATUS_DEVICE
    }

    private fun loadKey(alias: String): SecretKey? {
        val store = KeyStore.getInstance(KEYSTORE).apply { load(null) }
        return store.getKey(alias, null) as SecretKey?
    }

    private fun createKey(alias: String): SecretKey {
        fun spec(strongBox: Boolean) = KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setKeySize(256)
            .setRandomizedEncryptionRequired(true)
            .setIsStrongBoxBacked(strongBox)
            .build()
        val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, KEYSTORE)
        val strongBox = app.packageManager.hasSystemFeature("android.hardware.strongbox_keystore")
        if (strongBox) {
            try {
                generator.init(spec(true))
                return generator.generateKey()
            } catch (e: StrongBoxUnavailableException) {
                Log.i(TAG, "StrongBox unavailable for a new key; using the TEE")
            }
        }
        generator.init(spec(false))
        return generator.generateKey()
    }

    private fun keyLevel(key: SecretKey): Int = try {
        val info = SecretKeyFactory.getInstance(key.algorithm, KEYSTORE).getKeySpec(key, KeyInfo::class.java) as KeyInfo
        if (Build.VERSION.SDK_INT >= 31) {
            when (info.securityLevel) {
                KeyProperties.SECURITY_LEVEL_STRONGBOX -> LEVEL_STRONGBOX
                KeyProperties.SECURITY_LEVEL_TRUSTED_ENVIRONMENT -> LEVEL_TEE
                else -> LEVEL_SOFTWARE
            }
        } else {
            @Suppress("DEPRECATION")
            if (info.isInsideSecureHardware) LEVEL_TEE else LEVEL_SOFTWARE
        }
    } catch (e: Exception) {
        LEVEL_SOFTWARE
    }

    // --- Network ------------------------------------------------------------------------------

    /** The default network as NET_* bits. */
    @JvmStatic
    fun currentNetwork(): Int {
        val cm = app.getSystemService(ConnectivityManager::class.java) ?: return NET_ONLINE or NET_VALIDATED or NET_UNMETERED
        return networkBits(cm, cm.activeNetwork?.let { cm.getNetworkCapabilities(it) })
    }

    private fun networkBits(cm: ConnectivityManager, caps: NetworkCapabilities?): Int {
        var bits = 0
        if (caps != null && caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)) {
            bits = bits or NET_ONLINE
            if (caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)) bits = bits or NET_VALIDATED
            if (caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED)) bits = bits or NET_UNMETERED
        }
        if (cm.restrictBackgroundStatus == ConnectivityManager.RESTRICT_BACKGROUND_STATUS_ENABLED) bits = bits or NET_DATA_SAVER
        return bits
    }

    private fun watchNetwork() {
        val cm = app.getSystemService(ConnectivityManager::class.java) ?: return
        cm.registerDefaultNetworkCallback(object : ConnectivityManager.NetworkCallback() {
            override fun onCapabilitiesChanged(network: Network, caps: NetworkCapabilities) {
                nativeNetworkChanged(networkBits(cm, caps))
            }

            override fun onLost(network: Network) {
                nativeNetworkChanged(networkBits(cm, null))
            }
        })
        // Data Saver changes don't come through the network callback. A protected system
        // broadcast, so no export flag is needed; RECEIVER_NOT_EXPORTED keeps it closed anyway.
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                nativeNetworkChanged(currentNetwork())
            }
        }
        val filter = IntentFilter(ConnectivityManager.ACTION_RESTRICT_BACKGROUND_CHANGED)
        if (Build.VERSION.SDK_INT >= 33) app.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED)
        else app.registerReceiver(receiver, filter)
    }

    /** `[host, port, pacOnly ("1"/"0"), exclusions...]`, or null for a direct connection. */
    @JvmStatic
    fun defaultProxy(): Array<String>? {
        val cm = app.getSystemService(ConnectivityManager::class.java) ?: return null
        val proxy = cm.defaultProxy ?: return null
        val pac = proxy.pacFileUrl != null && proxy.pacFileUrl != Uri.EMPTY
        val host = proxy.host ?: ""
        if (host.isEmpty() && !pac) return null
        return arrayOf(host, proxy.port.toString(), if (pac) "1" else "0") + (proxy.exclusionList ?: emptyArray())
    }

    // --- TLS trust ----------------------------------------------------------------------------

    /** DER of every `system:` alias in AndroidCAStore; never `user:` ones. Null on failure. */
    @JvmStatic
    fun systemCaRoots(): Array<ByteArray>? = try {
        val store = KeyStore.getInstance("AndroidCAStore").apply { load(null) }
        store.aliases().toList()
            .filter { it.startsWith("system:") }
            .mapNotNull { (store.getCertificate(it) as? X509Certificate)?.encoded }
            .toTypedArray()
    } catch (e: Exception) {
        Log.e(TAG, "AndroidCAStore failed: ${e.javaClass.simpleName}")
        null
    }

    /** Aliases by prefix ("system:", "user:"), for the 14.1.3 emulator test only. */
    @JvmStatic
    fun caStoreAliasCount(prefix: String): Int = try {
        val store = KeyStore.getInstance("AndroidCAStore").apply { load(null) }
        store.aliases().toList().count { it.startsWith(prefix) }
    } catch (e: Exception) {
        -1
    }

    // --- JS sandbox (14.1.6, ADR-0255, ADR-0338) ---------------------------------------------

    /** attachJsBox: the isolated service didn't connect in time (the other codes are JsBoxService.ATTACH_*). */
    const val JSBOX_BIND_TIMEOUT = 4
    private const val JSBOX_BIND_TIMEOUT_S = 10L

    /** One binding per instance name; each is its own `:jsbox` process. */
    private class JsBoxBinding : ServiceConnection {
        val connected = CountDownLatch(1)
        @Volatile var binder: IBinder? = null

        override fun onServiceConnected(name: ComponentName, service: IBinder) {
            binder = service
            connected.countDown()
        }

        override fun onNullBinding(name: ComponentName) = connected.countDown()

        // The box died (watchdog, memory, seccomp, low-memory kill): unbind so it isn't restarted.
        // The engine sees its socket close and binds a new instance on the next call.
        override fun onServiceDisconnected(name: ComponentName) = dropJsBox(this)

        override fun onBindingDied(name: ComponentName) = dropJsBox(this)
    }

    private val jsBoxes = HashMap<String, JsBoxBinding>()
    private val jsBoxExecutor by lazy { Executors.newSingleThreadExecutor { Thread(it, "ytm.jsbox.bind") } }

    /**
     * Binds JsBoxService as the isolated instance [instance] and hands it [fd] (the engine's
     * socketpair end; owned from here on, closed on every path). Blocks up to 10 s for the bind.
     * Returns JsBoxService.ATTACH_* or [JSBOX_BIND_TIMEOUT].
     */
    @JvmStatic
    fun attachJsBox(instance: String, fd: Int): Int {
        val pfd = try {
            ParcelFileDescriptor.adoptFd(fd)
        } catch (e: Exception) {
            return JsBoxService.ATTACH_REFUSED
        }
        pfd.use {
            val binding = JsBoxBinding()
            synchronized(jsBoxes) {
                if (instance.isEmpty() || jsBoxes.containsKey(instance)) return JsBoxService.ATTACH_REFUSED
                jsBoxes[instance] = binding
            }
            val bound = try {
                app.bindIsolatedService(Intent(app, JsBoxService::class.java), Context.BIND_AUTO_CREATE, instance, jsBoxExecutor, binding)
            } catch (e: Exception) {
                Log.e(TAG, "bindIsolatedService failed: ${e.javaClass.simpleName}: ${e.message}")
                false
            }
            if (!bound) {
                detachJsBox(instance)
                return JsBoxService.ATTACH_FAILED
            }
            if (!binding.connected.await(JSBOX_BIND_TIMEOUT_S, TimeUnit.SECONDS)) {
                detachJsBox(instance)
                return JSBOX_BIND_TIMEOUT
            }
            val service = binding.binder
            if (service == null) {
                detachJsBox(instance)
                return JsBoxService.ATTACH_FAILED
            }
            val data = Parcel.obtain()
            val reply = Parcel.obtain()
            try {
                data.writeInterfaceToken(JsBoxService.DESCRIPTOR)
                data.writeFileDescriptor(pfd.fileDescriptor) // a dup crosses; ours closes with `use`
                service.transact(JsBoxService.ATTACH, data, reply, 0)
                reply.readException()
                val status = reply.readInt()
                if (status != JsBoxService.ATTACH_OK && status != JsBoxService.ATTACH_NO_FILTER) detachJsBox(instance)
                return status
            } catch (e: Exception) {
                Log.e(TAG, "jsbox attach failed: ${e.javaClass.simpleName}")
                detachJsBox(instance)
                return JsBoxService.ATTACH_FAILED
            } finally {
                data.recycle()
                reply.recycle()
            }
        }
    }

    /** Unbinds [instance]; the process ends once its socket closes. Unknown names are ignored. */
    @JvmStatic
    fun detachJsBox(instance: String) {
        val binding = synchronized(jsBoxes) { jsBoxes.remove(instance) } ?: return
        unbindQuietly(binding)
    }

    private fun dropJsBox(binding: JsBoxBinding) {
        val known = synchronized(jsBoxes) { jsBoxes.entries.removeIf { it.value === binding } }
        if (known) unbindQuietly(binding)
    }

    private fun unbindQuietly(binding: JsBoxBinding) {
        binding.connected.countDown()
        try {
            app.unbindService(binding)
        } catch (e: IllegalArgumentException) {
            // Already unbound.
        }
    }

    /**
     * Copies the vetted solver (yt-dlp-ejs, APK assets/ejs) to `noBackupFilesDir/jsbox/ejs`, where
     * CipherSolver::DefaultSolverDir() looks; CipherSolver checks both files' SHA-256 before use.
     */
    private fun installJsBoxSolver(context: Context) {
        try {
            val dir = File(context.noBackupFilesDir, "jsbox/ejs")
            if (!dir.isDirectory && !dir.mkdirs()) return
            for (name in arrayOf("core.min.js", "lib.min.js", "LICENSE")) {
                val bytes = context.assets.open("ejs/$name").use { it.readBytes() }
                val target = File(dir, name)
                if (target.isFile && target.length() == bytes.size.toLong() && target.readBytes().contentEquals(bytes)) continue
                val temp = File(dir, "$name.tmp")
                temp.writeBytes(bytes)
                if (!temp.renameTo(target)) temp.delete()
            }
        } catch (e: Exception) {
            Log.e(TAG, "solver install failed: ${e.javaClass.simpleName}")
        }
    }

    // --- Diagnostics --------------------------------------------------------------------------

    /** `"kind|timestampMs|status|description"`, newest first (kind = HostExitReason::Kind). */
    @JvmStatic
    fun recentExitReasons(): Array<String> = try {
        val am = app.getSystemService(ActivityManager::class.java)
        am.getHistoricalProcessExitReasons(app.packageName, 0, 16).map {
            val kind = when (it.reason) {
                ApplicationExitInfo.REASON_CRASH -> 1
                ApplicationExitInfo.REASON_CRASH_NATIVE -> 2
                ApplicationExitInfo.REASON_ANR -> 3
                ApplicationExitInfo.REASON_LOW_MEMORY -> 4
                ApplicationExitInfo.REASON_USER_REQUESTED, ApplicationExitInfo.REASON_USER_STOPPED -> 5
                ApplicationExitInfo.REASON_SIGNALED -> 6
                ApplicationExitInfo.REASON_EXIT_SELF -> 7
                else -> 0
            }
            "$kind|${it.timestamp}|${it.status}|${it.description ?: ""}"
        }.toTypedArray()
    } catch (e: Exception) {
        emptyArray()
    }

    @JvmStatic private external fun nativeNetworkChanged(bits: Int)
}
