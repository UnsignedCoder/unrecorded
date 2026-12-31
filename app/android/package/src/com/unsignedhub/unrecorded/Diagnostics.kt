package com.unsignedhub.unrecorded

import android.app.Activity
import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.ClipData
import android.content.Context
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.util.Log
import android.widget.Toast
import androidx.core.content.FileProvider
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.system.exitProcess

/**
 * Crash handling and the diagnostic bundle (ROADMAP 14.2.5, docs/PLATFORM_ANDROID.md "Crash
 * handling and diagnostics", ADR-0322, ADR-0323). Everything stays on the phone until the user
 * shares a bundle; nothing is uploaded.
 *
 *  - [installCrashWriter]: a default UncaughtExceptionHandler that writes the Java stack trace to
 *    `files/crash/crash-<time>-java.txt` (messages redacted) before the system's handler runs.
 *  - [recordExitReasons]: at each start, the ApplicationExitInfo entries since the last start
 *    become `files/crash/crash-<time>-exit-<reason>.txt`; a native crash's tombstone (API 31+)
 *    and an ANR's main thread are summarised by CrashTrace in libytm_engine.so.
 *  - [shareBundle]: the redacted zip (DiagnosticBundle, as on the desktop) in
 *    `cache/diagnostics/`, offered through the system share sheet with a per-intent read grant
 *    from [DiagnosticsFileProvider]. Bundles older than an hour are deleted.
 */
object Diagnostics {
    private const val TAG = "ytm.diag"
    /** Reports kept in files/crash (newest first). */
    private const val MAX_REPORTS = 20
    /** Largest trace read from ApplicationExitInfo (CrashTrace::MaxTombstoneBytes). */
    private const val MAX_TRACE_BYTES = 16 * 1024 * 1024
    private const val BUNDLE_DIR = "diagnostics"
    private const val BUNDLE_MAX_AGE_MS = 60 * 60 * 1000L
    private const val SEEN_FILE = "exit-seen"

    /** Debug builds: `am start -n <pkg>/.MainActivity -a <pkg>.action.TEST_CRASH --es kind java|native`. */
    const val ACTION_TEST_CRASH = "com.unsignedhub.unrecorded.action.TEST_CRASH"
    /** Debug builds: `am start -n <pkg>/.MainActivity -a <pkg>.action.SHARE_DIAGNOSTICS`. */
    const val ACTION_SHARE_DIAGNOSTICS = "com.unsignedhub.unrecorded.action.SHARE_DIAGNOSTICS"

    fun crashDir(context: Context) = File(context.filesDir, "crash")

    private fun stamp(timeMs: Long) = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date(timeMs))

    // --- Java crashes -------------------------------------------------------------------------

    /** Main process, first thing in Application.onCreate. The previous handler (the system's) still runs. */
    fun installCrashWriter(context: Context) {
        val app = context.applicationContext
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, error ->
            try {
                writeJavaCrash(app, thread, error)
            } catch (ignored: Throwable) {
                // Never let the writer hide the crash.
            }
            if (previous != null) {
                previous.uncaughtException(thread, error)
            } else {
                Process.killProcess(Process.myPid())
                exitProcess(10)
            }
        }
    }

    private fun writeJavaCrash(app: Context, thread: Thread, error: Throwable) {
        val now = System.currentTimeMillis()
        val text = StringBuilder()
        text.append("Unrecorded Java crash\n")
        text.append("When: ").append(stamp(now)).append('\n')
        text.append("App: ").append(appVersion(app)).append('\n')
        text.append("Android: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append(")\n")
        text.append("Thread: \"").append(clean(thread.name, 64)).append("\"\n\n")
        appendThrowable(text, error)
        writeReport(app, "crash-${stamp(now)}-java.txt", text.toString())
    }

    /** The cause chain: class, redacted message, at most 64 frames each, at most 8 deep. */
    private fun appendThrowable(out: StringBuilder, error: Throwable) {
        var current: Throwable? = error
        val seen = HashSet<Throwable>()
        var depth = 0
        while (current != null && depth < 8 && seen.add(current)) {
            if (depth > 0) out.append("Caused by: ")
            out.append(current.javaClass.name)
            current.message?.let { out.append(": ").append(redact(it)) }
            out.append('\n')
            val frames = current.stackTrace
            for (frame in frames.take(64)) out.append("    at ").append(frame.toString()).append('\n')
            if (frames.size > 64) out.append("    ... ").append(frames.size - 64).append(" more\n")
            current = current.cause
            depth++
        }
    }

    // --- Exit reasons (API 30+) ---------------------------------------------------------------

    /** Main process, after the engine library is loaded: reads the exits since the last start on a worker thread. */
    fun recordExitReasons(context: Context) {
        val app = context.applicationContext
        Thread({
            try {
                readExits(app)
                pruneBundles(app)
            } catch (e: Exception) {
                Log.w(TAG, "exit reasons: ${e.javaClass.simpleName}")
            }
        }, "ytm-exit-reader").start()
    }

    private fun readExits(app: Context) {
        val am = app.getSystemService(ActivityManager::class.java) ?: return
        val seenFile = File(app.noBackupFilesDir, SEEN_FILE)
        val lastSeen = try { seenFile.readText().trim().toLong() } catch (e: Exception) { 0L }
        val fresh = am.getHistoricalProcessExitReasons(app.packageName, 0, 16)
            .filter { it.timestamp > lastSeen && reasonName(it.reason) != null }
            .sortedBy { it.timestamp }
        var newest = lastSeen
        for (info in fresh) {
            writeReport(app, "crash-${stamp(info.timestamp)}-exit-${reasonName(info.reason)}.txt", exitReport(app, info))
            newest = maxOf(newest, info.timestamp)
            Log.i(TAG, "recorded an exit: ${reasonName(info.reason)}")
        }
        // Every entry counts as seen (also the ones not worth a report), so the next start reads only newer ones.
        val all = am.getHistoricalProcessExitReasons(app.packageName, 0, 1)
        newest = maxOf(newest, all.firstOrNull()?.timestamp ?: 0L)
        if (newest > lastSeen) seenFile.writeText(newest.toString())
    }

    /** The reasons worth a report; null for normal ends (user stop, exit, low-memory kills are kept). */
    private fun reasonName(reason: Int): String? = when (reason) {
        ApplicationExitInfo.REASON_CRASH -> "java"
        ApplicationExitInfo.REASON_CRASH_NATIVE -> "native"
        ApplicationExitInfo.REASON_ANR -> "anr"
        ApplicationExitInfo.REASON_LOW_MEMORY -> "low-memory"
        ApplicationExitInfo.REASON_SIGNALED -> "signaled"
        ApplicationExitInfo.REASON_INITIALIZATION_FAILURE -> "init-failure"
        ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE -> "excessive-resources"
        else -> null
    }

    private fun exitReport(app: Context, info: ApplicationExitInfo): String {
        val text = StringBuilder()
        text.append("Unrecorded exit report (ApplicationExitInfo, read at the next start)\n")
        text.append("Reason: ").append(reasonName(info.reason)).append(" (").append(info.reason).append(")\n")
        text.append("When: ").append(stamp(info.timestamp)).append('\n')
        text.append("Process: ").append(clean(info.processName ?: "", 128)).append('\n')
        text.append("Status: ").append(info.status)
            .append(if (info.reason == ApplicationExitInfo.REASON_CRASH_NATIVE || info.reason == ApplicationExitInfo.REASON_SIGNALED) " (signal)\n" else "\n")
        text.append("Importance: ").append(info.importance).append('\n')
        text.append("Memory: pss ").append(info.pss).append(" kB, rss ").append(info.rss).append(" kB\n")
        info.description?.let { text.append("Description: ").append(redact(it)).append('\n') }
        text.append("App now: ").append(appVersion(app)).append('\n')
        text.append('\n')
        val kind = when (info.reason) {
            ApplicationExitInfo.REASON_CRASH_NATIVE -> 2
            ApplicationExitInfo.REASON_ANR -> 3
            else -> 0
        }
        if (kind != 0) {
            val trace = try {
                info.traceInputStream?.use { stream -> readCapped(stream) }
            } catch (e: Exception) {
                null
            }
            text.append(
                if (trace == null) {
                    if (kind == 2 && Build.VERSION.SDK_INT < 31) "No tombstone: Android 11 keeps native crash traces only from Android 12 on.\n"
                    else "No trace was kept for this exit.\n"
                } else nativeSummariseTrace(kind, trace))
        } else if (info.reason == ApplicationExitInfo.REASON_CRASH) {
            text.append("The Java stack trace is in the crash-...-java.txt report written when it happened.\n")
        }
        return text.toString()
    }

    private fun readCapped(stream: java.io.InputStream): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        val buffer = ByteArray(64 * 1024)
        while (out.size() < MAX_TRACE_BYTES) {
            val read = stream.read(buffer, 0, minOf(buffer.size, MAX_TRACE_BYTES - out.size()))
            if (read < 0) break
            out.write(buffer, 0, read)
        }
        return out.toByteArray()
    }

    // --- Reports ------------------------------------------------------------------------------

    private fun writeReport(app: Context, name: String, text: String) {
        val dir = crashDir(app)
        dir.mkdirs()
        var target = File(dir, name)
        var n = 1
        while (target.exists() && n < 100) target = File(dir, name.removeSuffix(".txt") + "-${n++}.txt")
        val temp = File(dir, target.name + ".tmp")
        temp.writeText(text)
        if (!temp.renameTo(target)) temp.delete()
        dir.listFiles { f -> f.name.startsWith("crash-") && f.name.endsWith(".txt") }
            ?.sortedByDescending { it.name }
            ?.drop(MAX_REPORTS)
            ?.forEach { it.delete() }
    }

    /** File names in files/crash, newest first, one per line (the placeholder page and tests). */
    @JvmStatic
    fun reportNames(context: Context): String =
        crashDir(context).listFiles { f -> f.name.startsWith("crash-") && f.name.endsWith(".txt") }
            ?.map { it.name }?.sortedDescending()?.joinToString("\n") ?: ""

    // --- Redaction (Kotlin side; the bundle redacts again with BundleRedactor) -----------------

    private val urlQuery = Regex("(://[^\\s?#]*)[?#]\\S*")
    private val secretPair = Regex(
        "(?i)\\b(cookie|set-cookie|authorization|bearer|[\\w-]*token|[\\w-]*sapisid\\w*|sid|hsid|ssid|apisid|login_info|visitor[\\w-]*|api[_-]?key|key|password|secret|sig|signature)(\\s*[=:]\\s*)\\S+")
    private val email = Regex("[\\w.+-]+@[\\w-]+(\\.[\\w-]+)+")

    /** One line: URL queries, credential-looking pairs and e-mails removed, controls replaced, capped. */
    fun redact(text: String, max: Int = 300): String {
        var out = if (text.length > max * 4) text.substring(0, max * 4) else text
        out = urlQuery.replace(out) { it.groupValues[1] + "?<redacted>" }
        out = secretPair.replace(out) { it.groupValues[1] + it.groupValues[2] + "<redacted>" }
        out = email.replace(out, "<email>")
        return clean(out, max)
    }

    private fun clean(text: String, max: Int): String {
        val sb = StringBuilder()
        for (c in text) {
            if (sb.length >= max) { sb.append("..."); break }
            sb.append(if (c < ' ' || c == '\u007f' || Character.getType(c) == Character.FORMAT.toInt()) '?' else c)
        }
        return sb.toString()
    }

    private fun appVersion(context: Context): String = try {
        val info = context.packageManager.getPackageInfo(context.packageName, 0)
        val debug = context.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0
        "${info.versionName} (${info.longVersionCode})${if (debug) " debug" else ""}"
    } catch (e: Exception) {
        "?"
    }

    // --- The bundle ---------------------------------------------------------------------------

    /** Writes the bundle on a worker thread, then opens the share sheet. Any thread. */
    @JvmStatic
    fun shareBundle(context: Context) {
        val app = context.applicationContext
        val main = Handler(Looper.getMainLooper())
        Thread({
            val zip = try {
                pruneBundles(app, 0)
                val dir = File(app.cacheDir, BUNDLE_DIR).apply { mkdirs() }
                val about = arrayOf(
                    "App", appVersion(app),
                    "Operating system", "Android ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})",
                    "Device", "${Build.MANUFACTURER} ${Build.MODEL}",
                    "ABI", Build.SUPPORTED_ABIS.firstOrNull() ?: "?",
                    "Exit reports", reportNames(app).lines().count { it.isNotEmpty() }.toString())
                nativeWriteBundle(dir.absolutePath, crashDir(app).absolutePath, about)
            } catch (e: Throwable) {
                Log.w(TAG, "bundle failed: ${e.javaClass.simpleName}")
                ""
            }
            main.post {
                if (zip.isEmpty()) {
                    Toast.makeText(app, "Couldn't make the diagnostic bundle", Toast.LENGTH_LONG).show()
                    return@post
                }
                val uri = FileProvider.getUriForFile(app, "${app.packageName}.diagnostics", File(zip))
                val send = Intent(Intent.ACTION_SEND)
                    .setType("application/zip")
                    .putExtra(Intent.EXTRA_STREAM, uri)
                    .putExtra(Intent.EXTRA_SUBJECT, "Unrecorded diagnostic bundle")
                    .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                send.clipData = ClipData.newRawUri("", uri) // the read grant reaches the chosen app through the chooser
                val chooser = Intent.createChooser(send, "Share diagnostic bundle")
                if (context !is Activity) chooser.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                Log.i(TAG, "bundle ready; opening the share sheet")
                (context as? Activity ?: app).startActivity(chooser)
            }
        }, "ytm-diag-bundle").start()
    }

    /** Deletes bundles older than [maxAgeMs] (the share target had its hour to read one). */
    private fun pruneBundles(app: Context, maxAgeMs: Long = BUNDLE_MAX_AGE_MS) {
        val now = System.currentTimeMillis()
        File(app.cacheDir, BUNDLE_DIR).listFiles()?.forEach {
            if (now - it.lastModified() >= maxAgeMs || maxAgeMs == 0L) it.delete()
        }
    }

    // --- Debug-only tests ---------------------------------------------------------------------

    /** Handles the debug-only test actions; release builds ignore them. */
    fun handleDebugIntent(activity: Activity, intent: Intent?) {
        if (activity.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE == 0) return
        val action = intent?.action
        if (action != ACTION_TEST_CRASH && action != ACTION_SHARE_DIAGNOSTICS) return
        intent.action = Intent.ACTION_MAIN // once per intent, even if it is handed to us again
        when (action) {
            ACTION_TEST_CRASH -> {
                val kind = intent.getStringExtra("kind") ?: "java"
                Log.w(TAG, "deliberate $kind crash (debug test)")
                Handler(Looper.getMainLooper()).postDelayed({
                    if (kind == "native") nativeCrashForTest()
                    else throw IllegalStateException(
                        "debug test crash: token=abc123SECRET https://rr1.googlevideo.com/videoplayback?sig=SECRETSIG mail ada@example.com")
                }, 500)
            }
            ACTION_SHARE_DIAGNOSTICS -> shareBundle(activity)
        }
    }

    @JvmStatic private external fun nativeSummariseTrace(kind: Int, trace: ByteArray): String
    @JvmStatic private external fun nativeWriteBundle(outDir: String, crashDir: String, about: Array<String>): String
    @JvmStatic private external fun nativeCrashForTest()
}

/** The share-sheet provider for diagnostic bundles: `cache/diagnostics/` only, never exported, read grants per intent. */
class DiagnosticsFileProvider : FileProvider()
