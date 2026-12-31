package ru.rawandroid.astro

import android.net.Uri
import java.util.Locale
import kotlin.math.roundToInt

enum class AstroRole(val wire: String) {
    Lights("lights"),
    Darks("darks"),
    Flats("flats"),
    Bias("bias"),
    Exclude("unknown");

    fun next(): AstroRole = when (this) {
        Lights -> Darks
        Darks -> Flats
        Flats -> Bias
        Bias -> Exclude
        Exclude -> Lights
    }

    companion object {
        fun fromWire(s: String): AstroRole = entries.firstOrNull { it.wire == s } ?: Exclude
    }
}

data class AstroFrameInfo(
    val index: Int,
    val inputIndex: Int,
    val uri: String,
    val name: String,
    val camera: String,
    val lens: String,
    val iso: Float,
    val exposure: Float,
    val aperture: Float,
    val focal: Float,
    val timestamp: Long,
    val role: AstroRole,
    val hasStats: Boolean,
    val median: Double,
    val p99: Double,
)

data class AstroGroupInfo(
    val id: Int,
    val exposure: Float,
    val iso: Float,
    val label: String,
    val frames: List<Int>,
)

data class AstroData(
    val frames: List<AstroFrameInfo>,
    val groups: List<AstroGroupInfo>,
) {
    fun withFrameRole(index: Int, role: AstroRole): AstroData {
        val updated = frames.map { if (it.index == index) it.copy(role = role) else it }
        return AstroData(updated, buildGroups(updated))
    }

    companion object {
        /** Mirrors astro::rebuildGroups: ids assigned in frame order by (panel=0, exposure, iso). */
        fun buildGroups(frames: List<AstroFrameInfo>): List<AstroGroupInfo> {
            val order = LinkedHashMap<String, Triple<Float, Float, MutableList<Int>>>()
            frames.forEachIndexed { pos, f ->
                if (f.role != AstroRole.Lights) return@forEachIndexed
                val isoRounded = ((f.iso / 10.0).roundToInt() * 10)
                val expKey = String.format(Locale.US, "%.4g", f.exposure.toDouble())
                val key = "0|$expKey|$isoRounded"
                val entry = order.getOrPut(key) { Triple(f.exposure, isoRounded.toFloat(), mutableListOf()) }
                entry.third.add(pos)
            }
            return order.values.mapIndexed { id, (exp, iso, indices) ->
                AstroGroupInfo(id, exp, iso, groupLabel(exp, iso), indices)
            }
        }

        fun groupLabel(exposure: Float, iso: Float): String {
            val dur = when {
                exposure <= 0f -> "0s"
                exposure < 0.5f -> "1/${(1.0 / exposure).roundToInt()}s"
                exposure < 10f -> String.format(Locale.US, "%.1fs", exposure)
                else -> String.format(Locale.US, "%.0fs", exposure)
            }
            return "$dur ISO ${iso.roundToInt()}"
        }
    }
}

/** Selected files with their original URI list (kept for re-opening in the service). */
data class AstroSelection(
    val uris: List<Uri>,
    val data: AstroData,
)
