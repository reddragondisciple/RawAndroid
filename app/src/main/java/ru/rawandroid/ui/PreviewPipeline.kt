package ru.rawandroid.ui

import android.graphics.Bitmap
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.launch
import ru.rawandroid.engine.RawEngine
import ru.rawandroid.engine.RawSession
import ru.rawandroid.model.EditParams

private data class PreviewRequest(
    val params: EditParams,
    val fast: Boolean,
    val original: Boolean,
)

/**
 * Renders previews from a [RawSession] on demand. Keeps double buffers for
 * full-resolution and fast (reduced-size) previews so the bitmap currently on
 * screen is never written to while it is being drawn.
 */
class PreviewPipeline(
    scope: CoroutineScope,
    private val onFrame: (Bitmap, IntArray) -> Unit,
    private val onError: (String) -> Unit,
) {
    private var session: RawSession? = null
    private var generation = 0
    private var fullA: Bitmap? = null
    private var fullB: Bitmap? = null
    private var fastA: Bitmap? = null
    private var fastB: Bitmap? = null
    private var displayed: Bitmap? = null
    private val hist = IntArray(1024)
    private val trigger = MutableStateFlow<PreviewRequest?>(null)

    init {
        scope.launch {
            trigger.collectLatest { req ->
                if (req == null) return@collectLatest
                if (!req.fast) delay(40)
                render(req)
            }
        }
    }

    fun attach(newSession: RawSession) {
        detach()
        generation++
        session = newSession
        val p = newSession.previewSize
        fullA = Bitmap.createBitmap(p.width, p.height, Bitmap.Config.ARGB_8888)
        fullB = Bitmap.createBitmap(p.width, p.height, Bitmap.Config.ARGB_8888)
        val f = p.scaledToMax(RawEngine.FAST_PREVIEW_MAX)
        fastA = Bitmap.createBitmap(f.width, f.height, Bitmap.Config.ARGB_8888)
        fastB = Bitmap.createBitmap(f.width, f.height, Bitmap.Config.ARGB_8888)
        displayed = null
    }

    fun detach() {
        generation++
        trigger.value = null
        session = null
        displayed = null
        fullA = null
        fullB = null
        fastA = null
        fastB = null
    }

    fun request(params: EditParams, fast: Boolean, original: Boolean = false) {
        if (session == null) return
        trigger.value = PreviewRequest(params, fast, original)
    }

    private suspend fun render(req: PreviewRequest) {
        val gen = generation
        val s = session ?: return
        val target = if (req.fast) {
            s.previewSize.scaledToMax(RawEngine.FAST_PREVIEW_MAX)
        } else {
            s.previewSize
        }
        val a = if (req.fast) fastA else fullA
        val b = if (req.fast) fastB else fullB
        val bitmap = if (a != null && a !== displayed) a else b ?: return
        if (bitmap.width != target.width || bitmap.height != target.height) return
        val params = if (req.original) EditParams.DEFAULT else req.params
        try {
            s.renderPreview(
                params,
                bitmap,
                hist,
                if (req.fast) RawEngine.FAST_PREVIEW_MAX else 0,
            )
            if (gen != generation) return
            displayed = bitmap
            onFrame(bitmap, hist.copyOf())
        } catch (c: CancellationException) {
            throw c
        } catch (t: Throwable) {
            if (gen == generation) onError(t.message ?: "Render failed")
        }
    }
}
