package ru.rawandroid.data

import android.content.Context
import android.net.Uri
import org.json.JSONArray
import org.json.JSONObject

data class RecentFile(
    val uri: String,
    val name: String,
    val timestamp: Long,
)

class RecentFilesStore(context: Context) {
    private val prefs = context.applicationContext
        .getSharedPreferences("recent_files", Context.MODE_PRIVATE)

    fun load(): List<RecentFile> {
        val raw = prefs.getString(KEY, null) ?: return emptyList()
        return runCatching {
            val array = JSONArray(raw)
            (0 until array.length()).mapNotNull { i ->
                val obj = array.optJSONObject(i) ?: return@mapNotNull null
                val uri = obj.optString("uri").takeIf { it.isNotBlank() } ?: return@mapNotNull null
                RecentFile(
                    uri = uri,
                    name = obj.optString("name").ifBlank { "RAW" },
                    timestamp = obj.optLong("timestamp"),
                )
            }
        }.getOrDefault(emptyList())
    }

    fun add(uri: Uri, name: String) {
        val updated = buildList {
            add(RecentFile(uri.toString(), name, System.currentTimeMillis()))
            addAll(load().filterNot { it.uri == uri.toString() })
        }.take(MAX_ITEMS)
        save(updated)
    }

    fun remove(uri: String) {
        save(load().filterNot { it.uri == uri })
    }

    private fun save(files: List<RecentFile>) {
        val array = JSONArray()
        files.forEach { file ->
            array.put(
                JSONObject()
                    .put("uri", file.uri)
                    .put("name", file.name)
                    .put("timestamp", file.timestamp),
            )
        }
        prefs.edit().putString(KEY, array.toString()).apply()
    }

    private companion object {
        const val KEY = "items"
        const val MAX_ITEMS = 12
    }
}
