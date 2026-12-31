package com.unsignedhub.unrecorded

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import androidx.annotation.OptIn
import androidx.media3.common.util.BitmapLoader
import androidx.media3.common.util.UnstableApi
import com.google.common.util.concurrent.Futures
import com.google.common.util.concurrent.ListenableFuture
import com.google.common.util.concurrent.MoreExecutors
import java.io.IOException
import java.util.concurrent.Executors

/**
 * Artwork for the media notification and the system's media controls (ROADMAP 14.3.1). Every image
 * comes from the engine's ThumbnailCache, which fetches only from the allowlisted image hosts and
 * through the engine's network stack; Media3 never makes a request of its own. Decoded off the main
 * thread and scaled to at most [EngineSession.ARTWORK_PX]; the bytes are untrusted data, so anything
 * that isn't a plausible image is refused.
 */
@OptIn(UnstableApi::class)
class ThumbnailBitmapLoader : BitmapLoader {
    private val executor = MoreExecutors.listeningDecorator(Executors.newSingleThreadExecutor { r ->
        Thread(r, "ytm-artwork").apply { isDaemon = true }
    })

    override fun supportsMimeType(mimeType: String): Boolean = mimeType.startsWith("image/")

    override fun decodeBitmap(data: ByteArray): ListenableFuture<Bitmap> = executor.submit<Bitmap> { decode(data) }

    override fun loadBitmap(uri: Uri): ListenableFuture<Bitmap> {
        if (uri.scheme != "https") return Futures.immediateFailedFuture(IOException("artwork must be https"))
        return executor.submit<Bitmap> {
            val bytes = EngineSession.thumbnail(uri.toString(), EngineSession.ARTWORK_PX) ?: throw IOException("no artwork")
            decode(bytes)
        }
    }

    private fun decode(data: ByteArray): Bitmap {
        if (data.isEmpty() || data.size > MAX_BYTES) throw IOException("artwork size out of range")
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeByteArray(data, 0, data.size, bounds)
        if (bounds.outWidth <= 0 || bounds.outHeight <= 0 || bounds.outWidth > MAX_SIDE || bounds.outHeight > MAX_SIDE)
            throw IOException("not a plausible image")
        var sample = 1
        while (bounds.outWidth / (sample * 2) >= EngineSession.ARTWORK_PX && bounds.outHeight / (sample * 2) >= EngineSession.ARTWORK_PX) sample *= 2
        val options = BitmapFactory.Options().apply { inSampleSize = sample }
        return BitmapFactory.decodeByteArray(data, 0, data.size, options) ?: throw IOException("undecodable artwork")
    }

    private companion object {
        const val MAX_BYTES = 4 * 1024 * 1024
        const val MAX_SIDE = 4096
    }
}
