package ru.rawandroid.model

enum class WbMode(val native: Int) {
    MANUAL(0),
    AUTO(1),
    AS_SHOT(2),
}

/**
 * All non-destructive edit parameters. Values are passed to the native pipeline
 * as a fixed-order float array (see [toFloatArray]).
 */
data class EditParams(
    val exposure: Float = 0f,          // EV, -4..+4
    val temperature: Float = 5500f,    // Kelvin, 2000..12000 (5500 = neutral)
    val tint: Float = 0f,              // -100..100 (positive = magenta)
    val contrast: Float = 0f,          // -100..100
    val highlights: Float = 0f,        // -100..100
    val shadows: Float = 0f,           // -100..100
    val whites: Float = 0f,            // -100..100
    val blacks: Float = 0f,            // -100..100
    val saturation: Float = 0f,        // -100..100
    val vibrance: Float = 0f,          // -100..100
    val sharpen: Float = 0f,           // 0..100
    val nrLuma: Float = 0f,            // 0..100
    val nrChroma: Float = 0f,          // 0..100
    val wbMode: WbMode = WbMode.AS_SHOT,
) {
    fun toFloatArray(): FloatArray = floatArrayOf(
        exposure, temperature, tint, contrast, highlights, shadows, whites, blacks,
        saturation, vibrance, sharpen, nrLuma, nrChroma, wbMode.native.toFloat(),
    )

    fun withManualTemperature(value: Float): EditParams =
        copy(temperature = value, wbMode = WbMode.MANUAL)

    fun withManualTint(value: Float): EditParams =
        copy(tint = value, wbMode = WbMode.MANUAL)

    val isDefault: Boolean get() = this == DEFAULT

    companion object {
        val DEFAULT = EditParams()
        const val TEMP_MIN = 2000f
        const val TEMP_MAX = 12000f
        const val TEMP_NEUTRAL = 5500f
    }
}

/** White-balance presets. Temperature/tint are relative to the camera as-shot WB. */
enum class WbPreset(val mode: WbMode, val temperature: Float, val tint: Float) {
    AS_SHOT(WbMode.AS_SHOT, 5500f, 0f),
    AUTO(WbMode.AUTO, 5500f, 0f),
    DAYLIGHT(WbMode.MANUAL, 5500f, 0f),
    CLOUDY(WbMode.MANUAL, 6500f, 8f),
    SHADE(WbMode.MANUAL, 7500f, 12f),
    TUNGSTEN(WbMode.MANUAL, 3200f, 0f),
    FLUORESCENT(WbMode.MANUAL, 4000f, 18f),
}

fun EditParams.isPresetSelected(preset: WbPreset): Boolean = when (preset.mode) {
    WbMode.AS_SHOT -> wbMode == WbMode.AS_SHOT
    WbMode.AUTO -> wbMode == WbMode.AUTO
    WbMode.MANUAL -> wbMode == WbMode.MANUAL && temperature == preset.temperature && tint == preset.tint
}

fun EditParams.withPreset(preset: WbPreset): EditParams = when (preset.mode) {
    WbMode.AS_SHOT -> copy(wbMode = WbMode.AS_SHOT)
    WbMode.AUTO -> copy(wbMode = WbMode.AUTO)
    WbMode.MANUAL -> copy(wbMode = WbMode.MANUAL, temperature = preset.temperature, tint = preset.tint)
}
