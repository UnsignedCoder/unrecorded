package com.unsignedhub.unrecorded

import android.Manifest
import android.app.Activity
import android.app.NotificationManager
import android.content.ClipData
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.database.ContentObserver
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.provider.Settings
import android.util.Log
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowManager
import android.view.accessibility.AccessibilityManager
import android.window.BackEvent
import android.window.OnBackAnimationCallback
import android.window.OnBackInvokedDispatcher
import androidx.core.content.FileProvider
import java.io.File
import java.lang.ref.WeakReference
import java.security.MessageDigest
import java.util.UUID
import java.util.concurrent.Executors

/**
 * The phone UI's window on the system (ROADMAP 14.2.6, ADR-0325): the Kotlin half of the C++
 * MobilePlatform backend (app/Private/Platform/Android/MobilePlatformAndroid.cpp). One per process,
 * attached to the current MainActivity.
 *
 * System → QML: one snapshot (API level, insets and cutouts in dp, font and animator scales,
 * TalkBack, dark mode, the dynamic palette on API 31+, battery optimisation, notifications) is
 * pushed through `nativeSystemState` whenever any part changes. Qt keeps its own insets listener
 * for SafeArea; we only read `rootWindowInsets` on each layout pass, so the two never fight.
 *
 * QML → system: haptics, leaving the app, the document picker, the share sheet (FileProvider over
 * `cache/share/` only), keep-screen-on, the overlay touch filter, settings pages and the
 * notification permission. Every call from Qt's thread is posted to the main thread.
 *
 * The natives live in Qt's UI library (libUnrecorded), which loads after onCreate; the C++ side
 * binds them with RegisterNatives and then calls [onNativeReady]. Nothing native is called before.
 */
object AndroidUi {
    private const val TAG = "ytm.ui"
    private const val REQUEST_PICK = 0x5e01
    private const val REQUEST_NOTIFICATIONS = 0x5e02
    private const val SHARE_DIR = "share"
    private const val PICK_DIR = "picked"
    /** Share files older than this are deleted (PLATFORM_ANDROID.md "Exports"). */
    private const val SHARE_MAX_AGE_MS = 60L * 60 * 1000
    private const val SHARE_MAX_BYTES = 20L * 1024 * 1024

    // nativeSystemState flags, shared with MobilePlatformAndroid.cpp.
    private const val FLAG_SCREEN_READER = 1
    private const val FLAG_DARK = 2
    private const val FLAG_BATTERY_OPTIMIZED = 4
    private const val FLAG_NOTIFICATIONS = 8

    // nativeBackGesture phases.
    private const val BACK_STARTED = 0
    private const val BACK_PROGRESSED = 1
    private const val BACK_CANCELLED = 2

    private val main = Handler(Looper.getMainLooper())
    private val io = Executors.newSingleThreadExecutor { r -> Thread(r, "ytm-ui-io") }

    @Volatile private var nativeReady = false
    /** Weak so a missed detach can't keep a destroyed activity alive. */
    private var activityRef: WeakReference<Activity>? = null
    private val activity: Activity? get() = activityRef?.get()
    private var keepScreenOn = false
    private var filterObscured = false
    private var pickMaxBytes = 0L
    private var pushQueued = false
    private var lastPushed: String? = null
    private var animatorObserver: ContentObserver? = null
    private var backCallback: Any? = null
    /** The system splash (core-splashscreen) stays until Qt's first frame, or this many ms. */
    @Volatile var splashReleased = false
        private set

    private val layoutListener = View.OnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> schedulePush() }
    private val touchListener = AccessibilityManager.TouchExplorationStateChangeListener { schedulePush() }

    // --- lifecycle (MainActivity) ---

    /** MainActivity.onCreate, after super: watch the window and the settings that feed the snapshot. */
    fun attach(a: Activity) {
        activityRef = WeakReference(a)
        a.window.decorView.addOnLayoutChangeListener(layoutListener)
        a.getSystemService(AccessibilityManager::class.java)?.addTouchExplorationStateChangeListener(touchListener)
        if (animatorObserver == null) {
            animatorObserver = object : ContentObserver(main) {
                override fun onChange(selfChange: Boolean) = schedulePush()
            }.also {
                a.contentResolver.registerContentObserver(Settings.Global.getUriFor(Settings.Global.ANIMATOR_DURATION_SCALE), false, it)
            }
        }
        applyWindowFlags()
        io.execute { cleanShareDir(a.applicationContext) }
        schedulePush()
    }

    /** MainActivity.onDestroy: forget the activity (the next one attaches again). */
    fun detach(a: Activity) {
        if (activity !== a) return
        a.window.decorView.removeOnLayoutChangeListener(layoutListener)
        a.getSystemService(AccessibilityManager::class.java)?.removeTouchExplorationStateChangeListener(touchListener)
        animatorObserver?.let { a.contentResolver.unregisterContentObserver(it) }
        animatorObserver = null
        activityRef = null
    }

    /** MainActivity.onResume (after super, so our back callback sits above Qt's): permissions may have changed. */
    fun onResume(a: Activity) {
        registerBackCallback(a)
        schedulePush()
    }

    fun onPause(a: Activity) {
        unregisterBackCallback(a)
    }

    /** Font scale, dark mode, density: MainActivity declares configChanges, so they arrive here. */
    fun onConfigurationChanged() {
        schedulePush()
    }

    /** Qt's first frame (QAndroidApplication::hideSplashScreen → MainActivity.hideSplashScreen). */
    fun releaseSplash() {
        if (!splashReleased) Log.i(TAG, "splash: released")
        splashReleased = true
    }

    /** Called by the C++ backend once its natives are bound. */
    @JvmStatic
    fun onNativeReady() {
        nativeReady = true
        main.post { lastPushed = null; pushNow() }
    }

    // --- the snapshot ---

    private fun schedulePush() {
        if (pushQueued) return
        pushQueued = true
        main.post { pushQueued = false; pushNow() }
    }

    private fun pushNow() {
        val a = activity ?: return
        if (!nativeReady) return
        val res = a.resources
        val config = res.configuration
        val density = res.displayMetrics.density.takeIf { it > 0f } ?: 1f
        val insets = FloatArray(4)
        a.window.decorView.rootWindowInsets?.let { wi ->
            val i = wi.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
            insets[0] = i.top / density
            insets[1] = i.bottom / density
            insets[2] = i.left / density
            insets[3] = i.right / density
        }
        val animator = try {
            Settings.Global.getFloat(a.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f)
        } catch (e: Exception) { 1f }
        var flags = 0
        if (a.getSystemService(AccessibilityManager::class.java)?.isTouchExplorationEnabled == true) flags = flags or FLAG_SCREEN_READER
        if (config.uiMode and Configuration.UI_MODE_NIGHT_MASK == Configuration.UI_MODE_NIGHT_YES) flags = flags or FLAG_DARK
        if (a.getSystemService(PowerManager::class.java)?.isIgnoringBatteryOptimizations(a.packageName) == false) flags = flags or FLAG_BATTERY_OPTIMIZED
        if (a.getSystemService(NotificationManager::class.java)?.areNotificationsEnabled() != false) flags = flags or FLAG_NOTIFICATIONS
        val palette = readPalette(a)
        val key = "${insets.contentToString()} ${config.fontScale} $animator $flags ${palette.contentHashCode()}"
        if (key == lastPushed) return
        lastPushed = key
        // accent1 at tone 500 stands for the palette: a wallpaper or style change shows up here.
        val accent = if (palette.size > 7) "#%08X".format(palette[7]) else "-"
        Log.i(TAG, "state: api=${Build.VERSION.SDK_INT} insets(t,b,l,r)=${insets.joinToString(",")} font=${config.fontScale} " +
            "animator=$animator flags=$flags palette=${palette.size} accent500=$accent")
        nativeSystemState(Build.VERSION.SDK_INT, insets, config.fontScale, animator, flags, palette)
    }

    /** API 31+: accent1, accent2, neutral1, neutral2 × the 13 tones (0, 10, 50, 100 … 1000) as ARGB. Empty below. */
    private fun readPalette(context: Context): IntArray {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return IntArray(0)
        val ids = intArrayOf(
            android.R.color.system_accent1_0, android.R.color.system_accent1_10, android.R.color.system_accent1_50,
            android.R.color.system_accent1_100, android.R.color.system_accent1_200, android.R.color.system_accent1_300,
            android.R.color.system_accent1_400, android.R.color.system_accent1_500, android.R.color.system_accent1_600,
            android.R.color.system_accent1_700, android.R.color.system_accent1_800, android.R.color.system_accent1_900,
            android.R.color.system_accent1_1000,
            android.R.color.system_accent2_0, android.R.color.system_accent2_10, android.R.color.system_accent2_50,
            android.R.color.system_accent2_100, android.R.color.system_accent2_200, android.R.color.system_accent2_300,
            android.R.color.system_accent2_400, android.R.color.system_accent2_500, android.R.color.system_accent2_600,
            android.R.color.system_accent2_700, android.R.color.system_accent2_800, android.R.color.system_accent2_900,
            android.R.color.system_accent2_1000,
            android.R.color.system_neutral1_0, android.R.color.system_neutral1_10, android.R.color.system_neutral1_50,
            android.R.color.system_neutral1_100, android.R.color.system_neutral1_200, android.R.color.system_neutral1_300,
            android.R.color.system_neutral1_400, android.R.color.system_neutral1_500, android.R.color.system_neutral1_600,
            android.R.color.system_neutral1_700, android.R.color.system_neutral1_800, android.R.color.system_neutral1_900,
            android.R.color.system_neutral1_1000,
            android.R.color.system_neutral2_0, android.R.color.system_neutral2_10, android.R.color.system_neutral2_50,
            android.R.color.system_neutral2_100, android.R.color.system_neutral2_200, android.R.color.system_neutral2_300,
            android.R.color.system_neutral2_400, android.R.color.system_neutral2_500, android.R.color.system_neutral2_600,
            android.R.color.system_neutral2_700, android.R.color.system_neutral2_800, android.R.color.system_neutral2_900,
            android.R.color.system_neutral2_1000)
        return try {
            IntArray(ids.size) { context.getColor(ids[it]) }
        } catch (e: Exception) {
            Log.w(TAG, "dynamic colours unreadable: ${e.javaClass.simpleName}")
            IntArray(0)
        }
    }

    // --- calls from Qt's thread ---

    /**
     * View.performHapticFeedback on the decor view. It honours the system's touch feedback setting.
     * The log line is what the emulator checks read (there is no vibrator to feel there).
     */
    @JvmStatic
    fun performHaptic(constant: Int) {
        main.post {
            val view = activity?.window?.decorView ?: return@post
            val done = view.performHapticFeedback(constant)
            Log.i(TAG, "haptic: constant=$constant performed=$done")
        }
    }

    /** The last Back on Home: the task goes to the back and playback keeps running (ADR-0284). */
    @JvmStatic
    fun moveTaskToBack() {
        main.post { activity?.moveTaskToBack(true) }
    }

    /** ACTION_OPEN_DOCUMENT; the answer is a copy in cache/picked/ (ADR-0318), or "" when cancelled or too big. */
    @JvmStatic
    fun pickFile(mimeTypes: Array<String>, maxBytes: Long): Boolean {
        val a = activity ?: return false
        pickMaxBytes = maxBytes
        main.post {
            val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = if (mimeTypes.size == 1) mimeTypes[0] else "*/*"
                if (mimeTypes.size > 1) putExtra(Intent.EXTRA_MIME_TYPES, mimeTypes)
            }
            try {
                a.startActivityForResult(intent, REQUEST_PICK)
            } catch (e: Exception) {
                Log.w(TAG, "no document picker: ${e.javaClass.simpleName}")
                deliverPicked("")
            }
        }
        return true
    }

    /** MainActivity.onActivityResult. Returns true when the request was ours. */
    fun onActivityResult(a: Activity, requestCode: Int, resultCode: Int, data: Intent?): Boolean {
        if (requestCode != REQUEST_PICK) return false
        val uri = if (resultCode == Activity.RESULT_OK) data?.data else null
        if (uri == null) {
            deliverPicked("")
            return true
        }
        val app = a.applicationContext
        val limit = pickMaxBytes
        io.execute { deliverPicked(copyPicked(app, uri, limit)) }
        return true
    }

    /** Copies the document's bytes (never its name: the sender chooses it) into a fresh file. */
    private fun copyPicked(context: Context, uri: Uri, limit: Long): String {
        val dir = File(context.cacheDir, PICK_DIR)
        dir.listFiles()?.forEach { it.delete() } // one pick at a time: the previous copy is done with
        dir.mkdirs()
        val out = File(dir, "${UUID.randomUUID()}.bin")
        return try {
            var total = 0L
            context.contentResolver.openInputStream(uri).use { input ->
                if (input == null) return ""
                out.outputStream().use { output ->
                    val buffer = ByteArray(8192)
                    while (true) {
                        val n = input.read(buffer)
                        if (n < 0) break
                        total += n
                        if (total > limit) {
                            Log.w(TAG, "picked document over $limit bytes: refused")
                            output.close()
                            out.delete()
                            return ""
                        }
                        output.write(buffer, 0, n)
                    }
                }
            }
            out.absolutePath
        } catch (e: Exception) {
            Log.w(TAG, "picked document unreadable: ${e.javaClass.simpleName}")
            out.delete()
            ""
        }
    }

    private fun deliverPicked(path: String) {
        if (nativeReady) nativeFilePicked(path)
    }

    /** SHA-256 of the signing certificate as "AB:CD:…" (About, ADR-0261); empty when unreadable. */
    @JvmStatic
    fun signingCertificateSha256(): String {
        val a = activity ?: return ""
        return try {
            val info = a.packageManager.getPackageInfo(a.packageName, PackageManager.GET_SIGNING_CERTIFICATES)
            val signing = info.signingInfo ?: return ""
            // One current signer (v2/v3, no key rotation yet): show it; several signers are not ours.
            val signers = if (signing.hasMultipleSigners()) signing.apkContentsSigners else signing.signingCertificateHistory
            val cert = signers?.lastOrNull() ?: return ""
            MessageDigest.getInstance("SHA-256").digest(cert.toByteArray()).joinToString(":") { "%02X".format(it) }
        } catch (e: Exception) {
            Log.w(TAG, "signing certificate unreadable: ${e.javaClass.simpleName}")
            ""
        }
    }

    @JvmStatic
    fun setKeepScreenOn(on: Boolean) {
        main.post {
            keepScreenOn = on
            applyWindowFlags()
            Log.i(TAG, "keep screen on: $on")
        }
    }

    @JvmStatic
    fun setObscuredTouchFilter(on: Boolean) {
        main.post {
            filterObscured = on
            applyWindowFlags()
            Log.i(TAG, "obscured touch filter: $on")
        }
    }

    private fun applyWindowFlags() {
        val a = activity ?: return
        if (keepScreenOn) a.window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        else a.window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setFilter(a.window.decorView, filterObscured)
    }

    /** Qt draws into its own child views (one per window): each gets the filter. */
    private fun setFilter(view: View, on: Boolean) {
        view.filterTouchesWhenObscured = on
        if (view is ViewGroup) for (i in 0 until view.childCount) setFilter(view.getChildAt(i), on)
    }

    /**
     * The share sheet. Files go through the FileProvider and only from cache/share/: anything else
     * is copied there first under a random name. The chosen app gets read access to that one URI.
     */
    @JvmStatic
    fun share(text: String, subject: String, filePath: String, mimeType: String): Boolean {
        val a = activity ?: return false
        main.post {
            try {
                val send = Intent(Intent.ACTION_SEND)
                if (subject.isNotEmpty()) send.putExtra(Intent.EXTRA_SUBJECT, subject)
                if (filePath.isEmpty()) {
                    send.type = "text/plain"
                    send.putExtra(Intent.EXTRA_TEXT, text)
                } else {
                    val file = stageShareFile(a, File(filePath)) ?: return@post
                    val uri = FileProvider.getUriForFile(a, "${a.packageName}.share", file)
                    send.type = mimeType
                    send.putExtra(Intent.EXTRA_STREAM, uri)
                    send.clipData = ClipData.newRawUri("", uri)
                    send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                    if (text.isNotEmpty()) send.putExtra(Intent.EXTRA_TEXT, text)
                }
                a.startActivity(Intent.createChooser(send, null))
                Log.i(TAG, "share sheet: ${if (filePath.isEmpty()) "text" else mimeType}")
            } catch (e: Exception) {
                Log.w(TAG, "share failed: ${e.javaClass.simpleName}")
            }
        }
        return true
    }

    private fun stageShareFile(context: Context, source: File): File? {
        val dir = File(context.cacheDir, SHARE_DIR).apply { mkdirs() }
        val canonical = source.canonicalFile
        if (canonical.parentFile == dir.canonicalFile) return canonical
        if (!canonical.isFile || canonical.length() > SHARE_MAX_BYTES) {
            Log.w(TAG, "share: not a file, or too big")
            return null
        }
        val target = File(dir, "${UUID.randomUUID()}.${canonical.extension.filter { it.isLetterOrDigit() }.take(5).ifEmpty { "bin" }}")
        canonical.copyTo(target)
        return target
    }

    private fun cleanShareDir(context: Context) {
        val now = System.currentTimeMillis()
        File(context.cacheDir, SHARE_DIR).listFiles()?.forEach { if (now - it.lastModified() > SHARE_MAX_AGE_MS) it.delete() }
    }

    @JvmStatic
    fun openSystemSettings(page: String): Boolean {
        val a = activity ?: return false
        val intent = when (page) {
            "battery" -> Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS)
            "notifications" -> Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS).putExtra(Settings.EXTRA_APP_PACKAGE, a.packageName)
            "app" -> Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", a.packageName, null))
            else -> return false
        }
        main.post {
            try {
                a.startActivity(intent)
            } catch (e: Exception) {
                Log.w(TAG, "settings page $page: ${e.javaClass.simpleName}")
            }
        }
        return true
    }

    @JvmStatic
    fun requestNotifications(): Boolean {
        val a = activity ?: return false
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            a.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            // Never asked, or refused once (the system still shows the dialog): ask. Refused for
            // good (asked, and no rationale any more): only the settings page can change it.
            val canAsk = !wasAsked(a) || a.shouldShowRequestPermissionRationale(Manifest.permission.POST_NOTIFICATIONS)
            if (canAsk) {
                markAsked(a)
                main.post { a.requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), REQUEST_NOTIFICATIONS) }
                return true
            }
        }
        return openSystemSettings("notifications")
    }

    /** After one refusal the system no longer shows the dialog: we open the settings page instead. */
    private fun wasAsked(context: Context) =
        context.getSharedPreferences("ui", Context.MODE_PRIVATE).getBoolean("notifications_asked", false)

    private fun markAsked(context: Context) =
        context.getSharedPreferences("ui", Context.MODE_PRIVATE).edit().putBoolean("notifications_asked", true).apply()

    // --- predictive back (Android 14+, ADR-0327) ---

    /**
     * Qt registers a plain OnBackInvokedCallback in onResume that turns a back into the Back key.
     * Ours goes on top of it with the animation callbacks, so QML sees the swipe (MobilePlatform's
     * backGesture* signals); a commit still reaches Qt as the Back key, exactly as Qt's would.
     */
    private fun registerBackCallback(a: Activity) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.UPSIDE_DOWN_CAKE) return
        unregisterBackCallback(a)
        val callback = object : OnBackAnimationCallback {
            override fun onBackStarted(event: BackEvent) {
                Log.i(TAG, "back: started from the ${if (event.swipeEdge == BackEvent.EDGE_LEFT) "left" else "right"} edge")
                if (nativeReady) nativeBackGesture(BACK_STARTED, 0f, event.swipeEdge == BackEvent.EDGE_LEFT)
            }
            override fun onBackProgressed(event: BackEvent) {
                if (nativeReady) nativeBackGesture(BACK_PROGRESSED, event.progress, event.swipeEdge == BackEvent.EDGE_LEFT)
            }
            override fun onBackCancelled() {
                Log.i(TAG, "back: cancelled")
                if (nativeReady) nativeBackGesture(BACK_CANCELLED, 0f, false)
            }
            override fun onBackInvoked() {
                Log.i(TAG, "back: invoked, sent as the Back key")
                a.onKeyDown(KeyEvent.KEYCODE_BACK, KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_BACK))
                a.onKeyUp(KeyEvent.KEYCODE_BACK, KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_BACK))
            }
        }
        a.onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, callback)
        backCallback = callback
    }

    private fun unregisterBackCallback(a: Activity) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.UPSIDE_DOWN_CAKE) return
        (backCallback as? OnBackAnimationCallback)?.let { a.onBackInvokedDispatcher.unregisterOnBackInvokedCallback(it) }
        backCallback = null
    }

    @JvmStatic private external fun nativeSystemState(apiLevel: Int, insets: FloatArray, fontScale: Float, animatorScale: Float,
                                                      flags: Int, palette: IntArray)
    @JvmStatic private external fun nativeFilePicked(path: String)
    @JvmStatic private external fun nativeBackGesture(phase: Int, progress: Float, fromLeftEdge: Boolean)
}
