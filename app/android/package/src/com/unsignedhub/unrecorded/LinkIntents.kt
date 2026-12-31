package com.unsignedhub.unrecorded

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import android.util.Log

/**
 * Links and shared text from other apps (ROADMAP 14.2.4, ADR-0320). MainActivity hands every
 * intent here (onCreate and onNewIntent; it is singleTask). Only two shapes are taken:
 *  - ACTION_VIEW with the `unrecorded` scheme (the manifest's only VIEW filter): the data URI;
 *  - ACTION_SEND text/plain: EXTRA_TEXT. Streams (EXTRA_STREAM) and other types are ignored.
 *
 * Nothing is parsed or acted on here: the text is untrusted and goes, capped, to the Qt side's
 * LinkInbox (the desktop's LinkRouter), which waits for the shell. The UI never acts on its own
 * (ADR-0076). Nothing here starts another component from the intent (no intent redirection), and
 * the text is never logged.
 *
 * Qt may not be running yet (a cold start): the text waits in [pending] until the Qt side calls
 * [drain] at start; after that, [nativeLinkArrived] tells it to drain again.
 */
object LinkIntents {
    private const val TAG = "ytm.links"
    /** Longest text passed on (LinkIntake reads at most 8192 characters anyway). */
    const val MAX_TEXT = 8192
    /** Most intents kept while Qt isn't draining (the newest win). */
    private const val MAX_PENDING = 4

    private val pending = ArrayDeque<Pair<String, String>>()
    @Volatile private var qtListening = false

    /**
     * Takes the link or shared text from [intent], if it carries one, and clears it from the
     * activity so a recreation (rotation, process restore) doesn't deliver it again.
     * @param savedState onCreate's bundle: non-null means a recreated activity, whose intent was
     *        already handled.
     */
    fun handle(activity: Activity, intent: Intent?, savedState: Bundle?) {
        if (intent == null || savedState != null) return
        // Reopened from Recents: Android hands back the original intent, which was already handled.
        if (intent.flags and Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY != 0) return
        val item = when (intent.action) {
            Intent.ACTION_VIEW -> {
                val uri = intent.data
                if (uri?.scheme?.lowercase() != "unrecorded") null else "view" to (intent.dataString ?: "")
            }
            Intent.ACTION_SEND -> {
                if (intent.type?.lowercase()?.startsWith("text/plain") != true) null
                else "share" to (safeText(intent) ?: "")
            }
            else -> null
        } ?: return
        if (activity.intent === intent) activity.intent = Intent(Intent.ACTION_MAIN).setClass(activity, activity.javaClass)
        post(item.first, item.second.take(MAX_TEXT))
    }

    /** EXTRA_TEXT as text; a malformed extra (a hostile Parcelable) gives null instead of a crash. */
    private fun safeText(intent: Intent): String? = try {
        intent.getCharSequenceExtra(Intent.EXTRA_TEXT)?.toString()
    } catch (e: RuntimeException) {
        Log.w(TAG, "unreadable shared text: ${e.javaClass.simpleName}")
        null
    }

    private fun post(source: String, text: String) {
        synchronized(pending) {
            pending.addLast(source to text)
            while (pending.size > MAX_PENDING) pending.removeFirst()
        }
        Log.i(TAG, "intent: $source (${text.length} chars)")
        if (qtListening) {
            try {
                nativeLinkArrived()
            } catch (e: UnsatisfiedLinkError) {
                Log.w(TAG, "Qt side not bound")
            }
        }
    }

    /**
     * Called by the Qt side (AndroidLinks.cpp) at start and after each [nativeLinkArrived]:
     * returns `[source, text, source, text, ...]` and empties the queue.
     */
    @JvmStatic
    fun drain(): Array<String> {
        qtListening = true
        synchronized(pending) {
            val out = pending.flatMap { listOf(it.first, it.second) }.toTypedArray()
            pending.clear()
            return out
        }
    }

    /** Bound by the Qt library with RegisterNatives (AndroidLinks.cpp). */
    @JvmStatic private external fun nativeLinkArrived()
}
