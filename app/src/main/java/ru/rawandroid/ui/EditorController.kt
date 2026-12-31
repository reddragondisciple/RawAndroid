package ru.rawandroid.ui

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import ru.rawandroid.data.FileUtils
import ru.rawandroid.engine.RawEngine
import ru.rawandroid.engine.RawSession
import ru.rawandroid.export.ImageExporter
import ru.rawandroid.model.EditParams
import ru.rawandroid.model.ExportFormat
import ru.rawandroid.model.RawMetadata

data class EditorUiState(
    val loading: Boolean = true,
    val error: String? = null,
    val metadata: RawMetadata? = null,
    val preview: Bitmap? = null,
    val thumbnail: Bitmap? = null,
    val histogram: IntArray? = null,
    val params: EditParams = EditParams.DEFAULT,
    val showOriginal: Boolean = false,
    val autoExposureEv: Float = 0f,
    val exporting: Boolean = false,
    val exportError: String? = null,
    val fullSize: RawSession.Size? = null,
)

class EditorController(
    private val context: Context,
    private val uri: Uri,
    val displayName: String,
    private val scope: CoroutineScope,
) {
    var state by mutableStateOf(EditorUiState())
        private set

    private val lock = Any()
    private var closed = false
    private var session: RawSession? = null
    private val pipeline = PreviewPipeline(
        scope = scope,
        onFrame = { bitmap, hist -> state = state.copy(preview = bitmap, histogram = hist) },
        onError = { message -> state = state.copy(error = message) },
    )

    init {
        scope.launch { loadThumbnail() }
        scope.launch { load() }
    }

    /** Shows the embedded JPEG preview while the RAW is being decoded. */
    private suspend fun loadThumbnail() {
        try {
            val bytes = RawEngine.loadThumbnail(context, uri) ?: return
            val bmp = withContext(Dispatchers.Default) {
                BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
            } ?: return
            if (state.preview == null && state.thumbnail == null && !closed) {
                state = state.copy(thumbnail = bmp)
            }
        } catch (c: CancellationException) {
            throw c
        } catch (_: Throwable) {
            // A missing or unreadable preview is not an error.
        }
    }

    private suspend fun load() {
        try {
            val s = RawEngine.open(context, uri, RawEngine.PREVIEW_MAX)
            val accepted = synchronized(lock) {
                if (closed) {
                    false
                } else {
                    session = s
                    pipeline.attach(s)
                    true
                }
            }
            if (!accepted) {
                s.close()
                return
            }
            state = state.copy(
                loading = false,
                metadata = s.metadata,
                autoExposureEv = s.autoInfo.exposureEv,
                fullSize = s.fullSize,
                thumbnail = null,
            )
            pipeline.request(state.params, fast = false)
        } catch (c: CancellationException) {
            throw c
        } catch (t: Throwable) {
            state = state.copy(
                loading = false,
                error = t.message ?: t.javaClass.simpleName,
                thumbnail = null,
            )
        }
    }

    fun setParams(newParams: EditParams, fast: Boolean) {
        if (newParams == state.params && !state.showOriginal) {
            if (!fast) pipeline.request(newParams, fast = false)
            return
        }
        state = state.copy(params = newParams, showOriginal = false)
        pipeline.request(newParams, fast = fast)
    }

    fun commitParams() {
        pipeline.request(state.params, fast = false)
    }

    fun toggleOriginal() {
        val newValue = !state.showOriginal
        state = state.copy(showOriginal = newValue)
        pipeline.request(state.params, fast = false, original = newValue)
    }

    fun clearExportError() {
        state = state.copy(exportError = null)
    }

    fun export(
        format: ExportFormat,
        quality: Int,
        onSuccess: (String) -> Unit,
        onError: (String) -> Unit,
    ) {
        val s = session ?: return
        if (state.exporting) return
        val params = state.params
        state = state.copy(exporting = true, exportError = null)
        scope.launch {
            try {
                val savedName = withContext(Dispatchers.Default) {
                    val size = s.fullSize
                    val bmp = Bitmap.createBitmap(size.width, size.height, Bitmap.Config.ARGB_8888)
                    try {
                        s.renderFull(params, bmp, 0)
                        ImageExporter.export(
                            context, bmp, format, quality, FileUtils.baseName(displayName),
                        )
                        "${FileUtils.baseName(displayName)}.${format.extension}"
                    } finally {
                        bmp.recycle()
                    }
                }
                state = state.copy(exporting = false, exportError = null)
                onSuccess(savedName)
            } catch (c: CancellationException) {
                state = state.copy(exporting = false)
                throw c
            } catch (t: Throwable) {
                val message = t.message ?: t.javaClass.simpleName
                state = state.copy(exporting = false, exportError = message)
                onError(message)
            }
        }
    }

    fun close() {
        val s = synchronized(lock) {
            closed = true
            pipeline.detach()
            val current = session
            session = null
            current
        }
        s?.close()
    }
}
