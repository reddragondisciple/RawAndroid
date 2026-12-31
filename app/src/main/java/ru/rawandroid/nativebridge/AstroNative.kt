package ru.rawandroid.nativebridge

import android.graphics.Bitmap

/** Progress callback invoked from the native pipeline thread. */
interface AstroCallback {
    /**
     * stage: 0 calibration, 1 registration, 2 stacking, 3 HDR blend, 4 finishing.
     * done/total <= 0 means indeterminate progress for the stage.
     */
    fun onProgress(stage: Int, done: Int, total: Int, message: String)
}

/**
 * Low-level JNI bindings to libastro_engine.so (astro-core M4).
 * All heavy calls are blocking and must be invoked from a background thread.
 */
object AstroNative {
    init {
        System.loadLibrary("astro_engine")
    }

    external fun nativeVersion(): String

    external fun nativeLastError(): String

    /** Human-readable device/backend info or "unavailable: reason". */
    external fun nativeBackendInfo(backend: String): String

    /**
     * Scans SAF-selected RAW files. [inputsJson] = {"files":[{"path":"/proc/self/fd/N","name":"..."}]}.
     * Returns scan JSON: {"ok":true,"frames":[...],"groups":[...]} or {"ok":false,"error":"..."}.
     */
    external fun nativeScan(inputsJson: String): String

    /**
     * Runs the full astro pipeline (calibration -> registration -> stacking/HDR)
     * and writes master.f32 + master.json into [outDir]. Returns a result JSON.
     */
    external fun nativeRun(
        inputsJson: String,
        optionsJson: String,
        outDir: String,
        callback: AstroCallback?,
    ): String

    /** Requests cooperative cancellation of the running native job. */
    external fun nativeCancel()

    /** Returns [width, height] of the developed output for the given max long edge (0 = full). */
    external fun nativeDevelopInfo(masterJson: String, maxEdge: Int): IntArray

    /**
     * Develops master.json into [bitmap] (ARGB_8888) at maxEdge long edge (0 = full)
     * and optionally fills 4x256 histogram bins. Returns 0 on success.
     */
    external fun nativeDevelopToBitmap(
        masterJson: String,
        optionsJson: String,
        maxEdge: Int,
        bitmap: Bitmap,
        histogram: IntArray?,
    ): Int

    /** Develops master.json to an uncompressed 16-bit RGB TIFF at [outPath]. Returns 0 on success. */
    external fun nativeAstroExportTiff(
        masterJson: String,
        optionsJson: String,
        maxEdge: Int,
        outPath: String,
    ): Int
}
