package ru.rawandroid.ui

import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import ru.rawandroid.RawApp
import ru.rawandroid.data.FileUtils
import ru.rawandroid.data.SettingsStore
import ru.rawandroid.engine.RawEngine
import ru.rawandroid.engine.RawSession
import ru.rawandroid.export.ImageExporter
import ru.rawandroid.model.EditParams
import ru.rawandroid.model.ExportSettings

sealed interface BatchStatus {
    data object Pending : BatchStatus
    data object Processing : BatchStatus
    data class Done(val savedUri: Uri) : BatchStatus
    data class Failed(val message: String) : BatchStatus
}

data class BatchItem(
    val uri: Uri,
    val name: String,
    val status: BatchStatus = BatchStatus.Pending,
)

data class BatchUiState(
    val items: List<BatchItem>,
    val selectedIndex: Int = 0,
    val previewLoading: Boolean = true,
    val previewError: String? = null,
    val preview: Bitmap? = null,
    val histogram: IntArray? = null,
    val params: EditParams = SettingsStore.params,
    val export: ExportSettings = SettingsStore.export,
    val autoExposureEv: Float = 0f,
    val converting: Boolean = false,
    val currentIndex: Int = -1,
    val doneCount: Int = 0,
    val failedCount: Int = 0,
    val finished: Boolean = false,
)

class BatchController(
    private val context: Context,
    uris: List<Uri>,
    names: List<String>,
    private val scope: CoroutineScope,
) {
    var state by mutableStateOf(
        BatchUiState(
            items = uris.mapIndexed { i, u ->
                BatchItem(u, names.getOrElse(i) { FileUtils.displayName(context, u) })
            },
        ),
    )
        private set

    private val app = context.applicationContext as RawApp
    private val lock = Any()
    private var closed = false
    private var session: RawSession? = null
    private var loadJob: Job? = null
    private var batchJob: Job? = null

    private val pipeline = PreviewPipeline(
        scope = scope,
        onFrame = { bitmap, hist ->
            state = state.copy(
                preview = bitmap,
                histogram = hist,
                previewLoading = false,
                previewError = null,
            )
        },
        onError = { message ->
            state = state.copy(previewError = message, previewLoading = false)
        },
    )

    init {
        openPreview(0)
    }

    fun select(index: Int) {
        if (state.converting || index == state.selectedIndex || index !in state.items.indices) return
        state = state.copy(selectedIndex = index)
        openPreview(index)
    }

    private fun openPreview(index: Int) {
        loadJob?.cancel()
        val old = synchronized(lock) {
            if (closed) return
            pipeline.detach()
            val current = session
            session = null
            current
        }
        old?.let { s -> app.appScope.launch { s.close() } }
        state = state.copy(previewLoading = true, previewError = null, preview = null, histogram = null)
        loadJob = scope.launch {
            try {
                val uri = state.items.getOrNull(index)?.uri ?: return@launch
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
                    app.appScope.launch { s.close() }
                    return@launch
                }
                state = state.copy(previewLoading = false, autoExposureEv = s.autoInfo.exposureEv)
                pipeline.request(state.params, fast = false)
            } catch (c: CancellationException) {
                throw c
            } catch (t: Throwable) {
                state = state.copy(
                    previewLoading = false,
                    previewError = t.message ?: t.javaClass.simpleName,
                )
            }
        }
    }

    fun setParams(newParams: EditParams, fast: Boolean) {
        if (newParams == state.params) {
            if (!fast) pipeline.request(newParams, fast = false)
            return
        }
        state = state.copy(params = newParams)
        SettingsStore.params = newParams
        pipeline.request(newParams, fast = fast)
    }

    fun commitParams() {
        pipeline.request(state.params, fast = false)
    }

    fun updateExport(export: ExportSettings) {
        state = state.copy(export = export)
        SettingsStore.export = export
    }

    fun start() {
        if (state.converting) return
        loadJob?.cancel()
        val old = synchronized(lock) {
            pipeline.detach()
            val current = session
            session = null
            current
        }
        old?.let { s -> app.appScope.launch { s.close() } }
        state = state.copy(
            converting = true,
            finished = false,
            preview = null,
            histogram = null,
            previewLoading = false,
            previewError = null,
            doneCount = 0,
            failedCount = 0,
            currentIndex = -1,
            items = state.items.map { it.copy(status = BatchStatus.Pending) },
        )
        val params = state.params
        val export = state.export
        batchJob = scope.launch {
            var done = 0
            var failed = 0
            for (index in state.items.indices) {
                if (!isActive) break
                setStatus(index, BatchStatus.Processing)
                state = state.copy(currentIndex = index)
                try {
                    val saved = withContext(Dispatchers.Default) {
                        convertOne(state.items[index], params, export)
                    }
                    setStatus(index, BatchStatus.Done(saved))
                    done++
                } catch (c: CancellationException) {
                    setStatus(index, BatchStatus.Pending)
                    throw c
                } catch (t: Throwable) {
                    setStatus(index, BatchStatus.Failed(t.message ?: t.javaClass.simpleName))
                    failed++
                }
                state = state.copy(doneCount = done, failedCount = failed)
            }
            state = state.copy(
                converting = false,
                finished = true,
                currentIndex = -1,
                doneCount = done,
                failedCount = failed,
            )
            openPreview(state.selectedIndex)
        }
    }

    private fun setStatus(index: Int, status: BatchStatus) {
        state = state.copy(
            items = state.items.mapIndexed { i, item ->
                if (i == index) item.copy(status = status) else item
            },
        )
    }

    private suspend fun convertOne(
        item: BatchItem,
        params: EditParams,
        export: ExportSettings,
    ): Uri {
        // Small preview decode: only metadata, orientation and baseline gain are needed.
        val s = RawEngine.open(context, item.uri, 512)
        try {
            val size = s.fullSize
            val bmp = Bitmap.createBitmap(size.width, size.height, Bitmap.Config.ARGB_8888)
            try {
                s.renderFull(params, bmp, 0)
                return withContext(Dispatchers.IO) {
                    ImageExporter.export(
                        context, bmp, export.format, export.qualityFor(export.format),
                        FileUtils.baseName(item.name),
                    )
                }
            } finally {
                bmp.recycle()
            }
        } finally {
            s.close()
        }
    }

    fun close() {
        loadJob?.cancel()
        batchJob?.cancel()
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
