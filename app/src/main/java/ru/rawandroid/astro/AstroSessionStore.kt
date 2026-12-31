package ru.rawandroid.astro

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

data class AstroSessionInfo(
    val id: String,
    val dir: File,
    val masterJson: String,
    val summaryJson: String,
    val label: String,
    val profile: String,
    val framesUsed: Int,
    val totalSec: Double,
    val exportMaxEdge: Int,
    val createdAtMs: Long,
    val sizeBytes: Long,
)

/**
 * Persistent cache of completed astro sessions under filesDir/astro_sessions.
 * Each session keeps the linear master (master.f32 + master.json) and the
 * processing summary so the result can be reopened/exported without
 * re-stacking. The newest [MAX_SESSIONS] sessions are kept (LRU by time).
 */
object AstroSessionStore {
    const val MAX_SESSIONS = 3

    fun root(context: Context): File = File(context.filesDir, "astro_sessions").apply { mkdirs() }

    fun list(context: Context): List<AstroSessionInfo> {
        val dirs = root(context).listFiles()?.filter { it.isDirectory } ?: emptyList()
        return dirs.mapNotNull { readInfo(it) }.sortedByDescending { it.createdAtMs }
    }

    fun totalBytes(context: Context): Long {
        val dirs = root(context).listFiles() ?: return 0L
        return dirs.sumOf { dirSize(it) }
    }

    /**
     * Moves a completed run directory (cacheDir/astro/run_*) into persistent
     * storage, writes session.json metadata, trims old sessions.
     */
    @Synchronized
    fun persist(context: Context, runDir: File, summaryJson: String, exportMaxEdge: Int): AstroSessionInfo? {
        if (!runDir.isDirectory) return null
        val created = System.currentTimeMillis()
        val id = "s_$created"
        val dest = File(root(context), id)
        if (dest.exists()) dest.deleteRecursively()
        val moved = runDir.renameTo(dest)
        if (!moved) {
            runCatching {
                copyRecursively(runDir, dest)
                runDir.deleteRecursively()
            }.getOrElse {
                runCatching { dest.deleteRecursively() }
                return null
            }
        }
        val summary = runCatching { JSONObject(summaryJson) }.getOrNull() ?: JSONObject()
        val groups = summary.optJSONArray("groups") ?: JSONArray()
        var framesUsed = 0
        var label = ""
        if (groups.length() > 0) {
            val first = groups.optJSONObject(0)
            if (first != null) {
                framesUsed = first.optInt("frames_used", first.optInt("frames_requested", 0))
                label = first.optString("label", "")
            }
            for (i in 1 until groups.length()) {
                val g = groups.optJSONObject(i)
                if (g != null) framesUsed += g.optInt("frames_used", g.optInt("frames_requested", 0))
            }
        }
        val profile = summary.optString("profile", "")
        val totalSec = summary.optJSONObject("timings")?.optDouble("total_s", 0.0)
            ?: summary.optDouble("elapsedSec", 0.0)
        val meta = JSONObject()
            .put("id", id)
            .put("createdAtMs", created)
            .put("label", label)
            .put("profile", profile)
            .put("framesUsed", framesUsed)
            .put("totalSec", totalSec)
            .put("exportMaxEdge", exportMaxEdge)
            .put("summaryJson", summaryJson)
        runCatching { File(dest, "session.json").writeText(meta.toString()) }
        trim(context)
        return readInfo(dest)
    }

    @Synchronized
    fun trim(context: Context) {
        val sorted = list(context)
        if (sorted.size > MAX_SESSIONS) {
            sorted.drop(MAX_SESSIONS).forEach { info ->
                runCatching { info.dir.deleteRecursively() }
            }
        }
    }

    @Synchronized
    fun delete(context: Context, id: String): Boolean {
        if (id.isEmpty() || id.contains('/') || id.contains("..")) return false
        val dir = File(root(context), id)
        return dir.isDirectory && dir.deleteRecursively()
    }

    private fun readInfo(dir: File): AstroSessionInfo? {
        val masterJson = File(dir, "master.json")
        val metaFile = File(dir, "session.json")
        if (!masterJson.isFile || !metaFile.isFile) return null
        val masterName = runCatching { JSONObject(masterJson.readText()).optString("master_file", "master.f32") }
            .getOrDefault("master.f32")
        val masterBin = File(dir, masterName)
        if (!masterBin.isFile) return null
        val meta = runCatching { JSONObject(metaFile.readText()) }.getOrNull() ?: return null
        val createdAt = meta.optLong("createdAtMs", dir.lastModified())
        return AstroSessionInfo(
            id = meta.optString("id", dir.name),
            dir = dir,
            masterJson = masterJson.absolutePath,
            summaryJson = meta.optString("summaryJson", "{}"),
            label = meta.optString("label", ""),
            profile = meta.optString("profile", ""),
            framesUsed = meta.optInt("framesUsed", 0),
            totalSec = meta.optDouble("totalSec", 0.0),
            exportMaxEdge = meta.optInt("exportMaxEdge", 0),
            createdAtMs = createdAt,
            sizeBytes = dirSize(dir),
        )
    }

    private fun dirSize(dir: File): Long =
        dir.walkTopDown().filter { it.isFile }.sumOf { it.length() }

    private fun copyRecursively(src: File, dst: File) {
        if (src.isDirectory) {
            dst.mkdirs()
            src.listFiles()?.forEach { child ->
                copyRecursively(child, File(dst, child.name))
            }
        } else {
            dst.parentFile?.mkdirs()
            src.inputStream().use { input ->
                dst.outputStream().use { output -> input.copyTo(output) }
            }
        }
    }
}
