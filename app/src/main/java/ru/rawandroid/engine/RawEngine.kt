package ru.rawandroid.engine

import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.isActive
import kotlinx.coroutines.withContext
import ru.rawandroid.data.FileUtils
import ru.rawandroid.model.EditParams
import ru.rawandroid.model.RawMetadata
import ru.rawandroid.nativebridge.RawNative
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock
import kotlin.math.max
import kotlin.math.roundToInt

class RawDecodeException(message: String) : Exception(message)

data class AutoInfo(
    val wb: FloatArray,
    val exposureEv: Float,
)

/**
 * A decoded RAW file kept in native memory. The session holds the original file
 * bytes plus a linear preview buffer; [renderPreview] renders adjustments from
 * the cached buffer and [renderFull] re-decodes at full resolution.
 *
 * All native calls are serialized with a lock and executed on [Dispatchers.Default].
 */
class RawSession internal constructor(
    private val handle: Long,
    val metadata: RawMetadata,
    val previewSize: Size,
    val fullSize: Size,
    val autoInfo: AutoInfo,
) : AutoCloseable {

    data class Size(val width: Int, val height: Int) {
        fun scaledToMax(maxEdge: Int): Size {
            if (maxEdge <= 0 || max(width, height) <= maxEdge) return this
            val scale = maxEdge.toFloat() / max(width, height)
            return Size(
                max(1, (width * scale).roundToInt()),
                max(1, (height * scale).roundToInt()),
            )
        }
    }

    private val lock = ReentrantLock()
    @Volatile
    private var closed = false

    suspend fun renderPreview(
        params: EditParams,
        bitmap: Bitmap,
        histogram: IntArray?,
        maxEdge: Int = 0,
    ): Unit = withContext(Dispatchers.Default) {
        lock.withLock {
            if (closed) throw RawDecodeException("Session is closed")
            val rc = RawNative.nativeRenderPreview(
                handle, params.toFloatArray(), bitmap, maxEdge, histogram,
            )
            if (rc != 0) throw RawDecodeException(RawNative.nativeLastError())
        }
    }

    suspend fun renderFull(
        params: EditParams,
        bitmap: Bitmap,
        maxEdge: Int = 0,
    ): Unit = withContext(Dispatchers.Default) {
        lock.withLock {
            if (closed) throw RawDecodeException("Session is closed")
            val rc = RawNative.nativeRenderFull(handle, params.toFloatArray(), bitmap, maxEdge)
            if (rc != 0) throw RawDecodeException(RawNative.nativeLastError())
        }
    }

    override fun close() {
        lock.withLock {
            if (!closed) {
                closed = true
                RawNative.nativeClose(handle)
            }
        }
    }
}

object RawEngine {
    /** Long edge of the cached linear preview used for editing. */
    const val PREVIEW_MAX = 1600

    /** Long edge used for fast previews while a slider is being dragged. */
    const val FAST_PREVIEW_MAX = 960

    /**
     * Opens a RAW from a content [uri]. When the provider exposes a seekable
     * file descriptor (local storage, most document providers), the file is read
     * directly by the native code, avoiding a copy through the Java heap.
     */
    suspend fun open(context: Context, uri: Uri, previewMax: Int = PREVIEW_MAX): RawSession {
        val pfd = withContext(Dispatchers.IO) {
            runCatching { context.contentResolver.openFileDescriptor(uri, "r") }.getOrNull()
        }
        if (pfd != null) {
            try {
                if (pfd.statSize > 0) {
                    val handle = openHandleCancellable { RawNative.nativeOpenFd(pfd.fd, previewMax) }
                    if (handle != 0L) return createSession(handle)
                    val error = RawNative.nativeLastError()
                    if (!error.startsWith("fd:")) throw RawDecodeException(error)
                }
            } finally {
                runCatching { pfd.close() }
            }
        }
        val bytes = withContext(Dispatchers.IO) { FileUtils.readBytes(context, uri) }
        return open(bytes, previewMax)
    }

    suspend fun open(bytes: ByteArray, previewMax: Int = PREVIEW_MAX): RawSession {
        val handle = openHandleCancellable { RawNative.nativeOpen(bytes, previewMax) }
        if (handle == 0L) throw RawDecodeException(RawNative.nativeLastError())
        return createSession(handle)
    }

    /**
     * Runs a blocking native open on [Dispatchers.Default] in a non-cancellable
     * block so that the resulting handle is always returned to us, then closes it
     * if the calling coroutine has been cancelled in the meantime. Without this,
     * prompt cancellation would discard the handle and leak native memory.
     */
    private suspend fun openHandleCancellable(block: () -> Long): Long {
        val handle = withContext(Dispatchers.Default + NonCancellable) { block() }
        if (!currentCoroutineContext().isActive) {
            if (handle != 0L) RawNative.nativeClose(handle)
            throw CancellationException("RAW open cancelled")
        }
        return handle
    }

    /**
     * Extracts the embedded JPEG preview (if any) so the UI can show something
     * immediately while the full RAW decode is still running. Never throws for
     * missing previews or unreadable files: returns null in that case.
     */
    suspend fun loadThumbnail(context: Context, uri: Uri): ByteArray? {
        val pfd = withContext(Dispatchers.IO) {
            runCatching { context.contentResolver.openFileDescriptor(uri, "r") }.getOrNull()
        }
        if (pfd != null) {
            try {
                if (pfd.statSize > 0) {
                    return withContext(Dispatchers.Default) {
                        RawNative.nativeExtractThumbFd(pfd.fd)
                    }
                }
            } catch (_: Throwable) {
                return null
            } finally {
                runCatching { pfd.close() }
            }
        }
        return try {
            val bytes = withContext(Dispatchers.IO) { FileUtils.readBytes(context, uri) }
            withContext(Dispatchers.Default) { RawNative.nativeExtractThumb(bytes) }
        } catch (_: Throwable) {
            null
        }
    }

    private fun createSession(handle: Long): RawSession {
        try {
            val meta = RawMetadata.fromArray(RawNative.nativeGetMetadata(handle))
            val ps = RawNative.nativeGetPreviewSize(handle)
            val fs = RawNative.nativeGetFullSize(handle)
            val auto = RawNative.nativeGetAutoInfo(handle)
            return RawSession(
                handle = handle,
                metadata = meta,
                previewSize = RawSession.Size(ps[0], ps[1]),
                fullSize = RawSession.Size(fs[0], fs[1]),
                autoInfo = AutoInfo(floatArrayOf(auto[0], auto[1], auto[2]), auto[3]),
            )
        } catch (t: Throwable) {
            RawNative.nativeClose(handle)
            throw t
        }
    }

    fun version(): String = runCatching { RawNative.nativeVersion() }.getOrDefault("RawEngine")
}
