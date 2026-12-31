package ru.rawandroid.nativebridge

import android.graphics.Bitmap

/**
 * Low-level JNI bindings to `libraw_engine.so`. All calls are blocking;
 * use [ru.rawandroid.engine.RawEngine] for a coroutine-friendly wrapper.
 */
object RawNative {
    init {
        System.loadLibrary("raw_engine")
    }

    external fun nativeVersion(): String

    external fun nativeLastError(): String

    /** Returns a native handle or 0 on failure (see [nativeLastError]). */
    external fun nativeOpen(data: ByteArray, previewMax: Int): Long

    /**
     * Opens a RAW from a seekable file descriptor without copying it through the
     * Java heap. Returns a native handle or 0 on failure (see [nativeLastError]).
     */
    external fun nativeOpenFd(fd: Int, previewMax: Int): Long

    /** Returns embedded JPEG preview bytes, or null if the file has none. */
    external fun nativeExtractThumb(data: ByteArray): ByteArray?

    /** Same as [nativeExtractThumb], reading from a seekable file descriptor. */
    external fun nativeExtractThumbFd(fd: Int): ByteArray?

    external fun nativeClose(handle: Long)

    /** Metadata fields, see [ru.rawandroid.model.RawMetadata.fromArray]. */
    external fun nativeGetMetadata(handle: Long): Array<String>

    external fun nativeGetPreviewSize(handle: Long): IntArray

    external fun nativeGetFullSize(handle: Long): IntArray

    /** [autoWbR, autoWbG, autoWbB, autoExposureEv]. */
    external fun nativeGetAutoInfo(handle: Long): FloatArray

    /**
     * Renders the cached preview into [bitmap] (ARGB_8888). When [maxSize] > 0 the
     * output is downscaled so that its long edge equals [maxSize] (for fast
     * interactive updates); pass 0 for the full preview resolution.
     * [histogram] receives 4 x 256 bins (R, G, B, luminance) when non-null.
     * Returns 0 on success.
     */
    external fun nativeRenderPreview(
        handle: Long,
        params: FloatArray,
        bitmap: Bitmap,
        maxSize: Int,
        histogram: IntArray?,
    ): Int

    /**
     * Decodes the RAW at full resolution and renders it into [bitmap] whose size
     * must match the expected output size (see [expectedFullSize]). Returns 0 on success.
     */
    external fun nativeRenderFull(
        handle: Long,
        params: FloatArray,
        bitmap: Bitmap,
        maxSize: Int,
    ): Int
}
