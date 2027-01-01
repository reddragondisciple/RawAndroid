package ru.rawandroid.astro

import android.content.Context
import android.net.Uri
import android.os.PowerManager
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import ru.rawandroid.data.FileUtils
import ru.rawandroid.nativebridge.AstroNative
import java.io.File
import java.io.IOException

class AstroController(
    private val context: Context,
    private val scope: CoroutineScope,
) {
    var uris: List<Uri> by mutableStateOf(emptyList())
        private set
    var frames: List<AstroFrameInfo> by mutableStateOf(emptyList())
        private set
    var groups: List<AstroGroupInfo> by mutableStateOf(emptyList())
        private set
    var selectedGroupIds: Set<Int> by mutableStateOf(emptySet())
        private set
    var analyzing by mutableStateOf(false)
        private set
    var scanError: String? by mutableStateOf(null)
        private set
    var profile: String by mutableStateOf("fast")
        private set
    var backend: String by mutableStateOf("auto")
        private set
    var method: String by mutableStateOf("auto")
        private set
    var drizzlePixfrac: Float by mutableStateOf(0.8f)
        private set
    var drizzleSigma: Float by mutableStateOf(2.5f)
        private set
    var drizzleScale: Int by mutableStateOf(1)
        private set
    var drizzleGpu: Boolean by mutableStateOf(false)
        private set
    var backendInfo: String by mutableStateOf("")
        private set

    val hasLights: Boolean get() = frames.any { it.role == AstroRole.Lights }

    fun refreshBackendInfo() {
        val b = backend
        scope.launch {
            backendInfo = withContext(Dispatchers.IO) { AstroNative.nativeBackendInfo(b) }
        }
    }

    fun analyze(newUris: List<Uri>) {
        if (newUris.isEmpty()) return
        for (u in newUris) {
            runCatching {
                context.contentResolver.takePersistableUriPermission(
                    u, android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION,
                )
            }
        }
        uris = newUris
        frames = emptyList()
        groups = emptyList()
        selectedGroupIds = emptySet()
        scanError = null
        analyzing = true
        scope.launch {
            val result = withContext(Dispatchers.IO) {
                runCatching { scanOnDisk(newUris) }
            }
            analyzing = false
            result.onSuccess { data ->
                frames = data.frames
                groups = data.groups
                val largest = data.groups.maxByOrNull { it.frames.size } ?: data.groups.firstOrNull()
                selectedGroupIds = if (largest != null) setOf(largest.id) else emptySet()
                refreshBackendInfo()
            }.onFailure {
                scanError = it.message ?: "scan failed"
            }
        }
    }

    private fun scanOnDisk(uris: List<Uri>): AstroData {
        val pfds = mutableListOf<android.os.ParcelFileDescriptor>()
        try {
            val files = JSONArray()
            val names = ArrayList<String>(uris.size)
            for (u in uris) {
                val pfd = context.contentResolver.openFileDescriptor(u, "r")
                    ?: throw IOException("Cannot open ${FileUtils.displayName(context, u)}")
                pfds.add(pfd)
                val name = FileUtils.displayName(context, u)
                names.add(name)
                files.put(JSONObject().put("path", "/proc/self/fd/${pfd.fd}").put("name", name))
            }
            val resp = JSONObject(AstroNative.nativeScan(JSONObject().put("files", files).toString()))
            if (!resp.optBoolean("ok", false)) {
                throw IOException(resp.optString("error", "scan failed"))
            }
            val arr = resp.optJSONArray("frames") ?: JSONArray()
            val out = ArrayList<AstroFrameInfo>(arr.length())
            for (i in 0 until arr.length()) {
                val f = arr.getJSONObject(i)
                val inputIndex = f.optInt("inputIndex", i)
                val uriStr = if (inputIndex in uris.indices) uris[inputIndex].toString()
                else uris.getOrNull(i)?.toString().orEmpty()
                out.add(
                    AstroFrameInfo(
                        index = f.optInt("index", i),
                        inputIndex = inputIndex,
                        uri = uriStr,
                        name = f.optString("name", names.getOrElse(i) { "RAW" }),
                        camera = f.optString("camera", ""),
                        lens = f.optString("lens", ""),
                        iso = f.optDouble("iso", 0.0).toFloat(),
                        exposure = f.optDouble("exposure", 0.0).toFloat(),
                        aperture = f.optDouble("aperture", 0.0).toFloat(),
                        focal = f.optDouble("focal", 0.0).toFloat(),
                        timestamp = f.optLong("timestamp", 0L),
                        role = AstroRole.fromWire(f.optString("role", "lights")),
                        hasStats = f.optBoolean("hasStats", false),
                        median = f.optDouble("median", 0.0),
                        p99 = f.optDouble("p99", 0.0),
                    )
                )
            }
            out.sortBy { it.index }
            if (out.isEmpty()) throw IOException("no readable RAW files")
            val built = AstroData.buildGroups(out)
            return AstroData(out, built)
        } finally {
            pfds.forEach { runCatching { it.close() } }
        }
    }

    fun cycleRole(index: Int) {
        val target = frames.firstOrNull { it.index == index } ?: return
        val data = AstroData(frames, groups).withFrameRole(index, target.role.next())
        frames = data.frames
        groups = data.groups
        val ids = groups.map { it.id }.toSet()
        val kept = selectedGroupIds.intersect(ids)
        selectedGroupIds = when {
            kept.isNotEmpty() -> kept
            groups.isNotEmpty() -> setOf(groups.maxByOrNull { it.frames.size }!!.id)
            else -> emptySet()
        }
    }

    fun selectProfile(value: String) {
        if (value == "ultra" && profile != "ultra") {
            drizzleScale = 2
            drizzleGpu = false
        }
        profile = value
    }
    fun selectBackend(value: String) {
        backend = value
        refreshBackendInfo()
    }
    fun selectMethod(value: String) { method = value }
    fun selectDrizzlePixfrac(value: Float) { drizzlePixfrac = value.coerceIn(0.5f, 0.95f) }
    fun selectDrizzleSigma(value: Float) { drizzleSigma = value.coerceIn(0f, 5f) }
    fun selectDrizzleScale(value: Int) { drizzleScale = if (value >= 2) 2 else 1 }
    fun selectDrizzleGpu(value: Boolean) { drizzleGpu = value }

    fun toggleGroup(id: Int) {
        val next = selectedGroupIds.toMutableSet()
        if (next.contains(id)) {
            if (next.size > 1) next.remove(id)
        } else {
            next.add(id)
        }
        selectedGroupIds = next
    }

    fun startProcessing() {
        if (frames.isEmpty() || selectedGroupIds.isEmpty()) return
        val pm = context.getSystemService(PowerManager::class.java)
        val thermal = pm?.currentThermalStatus ?: PowerManager.THERMAL_STATUS_NONE
        val nativeFrames = JSONArray()
        for (f in frames) {
            val o = JSONObject()
                .put("uri", f.uri)
                .put("name", f.name)
                .put("role", f.role.wire)
                .put("panel", 0)
                .put("camera", f.camera)
                .put("lens", f.lens)
                .put("iso", f.iso.toDouble())
                .put("exposure", f.exposure.toDouble())
                .put("aperture", f.aperture.toDouble())
                .put("focal", f.focal.toDouble())
                .put("timestamp", f.timestamp)
                .put("hasStats", f.hasStats)
                .put("median", f.median)
                .put("p99", f.p99)
            nativeFrames.put(o)
        }
        // Largest selected group first: becomes the HDR reference sensitivity.
        val orderedGroups = groups.filter { selectedGroupIds.contains(it.id) }
            .sortedWith(compareByDescending<AstroGroupInfo> { it.frames.size }.thenBy { it.id })
            .map { it.id }
        val options = JSONObject()
            .put("profile", profile)
            .put("backend", backend)
            .put("method", method)
            .put("drizzlePixfrac", drizzlePixfrac.toDouble())
            .put("drizzleSigma", drizzleSigma.toDouble())
            .put("drizzleScale", drizzleScale)
            .put("drizzleBackend", if (drizzleGpu) "vulkan" else "cpu")
            .put("groups", JSONArray(orderedGroups))
            .put("pauseMs", if (thermal >= PowerManager.THERMAL_STATUS_MODERATE) 20 else 0)
        val payload = JSONObject()
            .put("name", "astro")
            .put("frames", nativeFrames)
            .put("options", options)
        val primaryGroup = groups.firstOrNull { it.id == orderedGroups.firstOrNull() }
        val compareFrame = primaryGroup?.frames?.firstNotNullOfOrNull { frames.getOrNull(it) }
            ?: frames.firstOrNull { it.role == AstroRole.Lights }
        if (compareFrame != null) {
            payload.put(
                "compare",
                JSONObject().put("uri", compareFrame.uri).put("name", compareFrame.name),
            )
        }
        val astroRoot = File(context.cacheDir, "astro")
        if (astroRoot.exists()) {
            astroRoot.listFiles()?.forEach { old ->
                runCatching { old.deleteRecursively() }
            }
        }
        val outDir = File(astroRoot, "run_${System.currentTimeMillis()}").absolutePath
        AstroJobStore.clear()
        AstroService.start(context, payload.toString(), outDir)
    }

    fun cancelProcessing() {
        AstroService.cancel(context)
    }
}
