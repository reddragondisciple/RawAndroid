package ru.rawandroid.model

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class EditParamsTest {
    @Test
    fun defaultParamsMatchNativeLayout() {
        val array = EditParams.DEFAULT.toFloatArray()
        assertEquals(14, array.size)
        assertEquals(0f, array[0], 0f)          // exposure
        assertEquals(5500f, array[1], 0f)       // temperature
        assertEquals(0f, array[2], 0f)          // tint
        assertEquals(0f, array[12], 0f)         // nr chroma
        assertEquals(WbMode.AS_SHOT.native.toFloat(), array[13], 0f)
    }

    @Test
    fun allFieldsAreSerializedInOrder() {
        val params = EditParams(
            exposure = 1.5f, temperature = 7000f, tint = 12f, contrast = 20f,
            highlights = -30f, shadows = 40f, whites = 10f, blacks = -15f,
            saturation = 25f, vibrance = 35f, sharpen = 45f, nrLuma = 55f,
            nrChroma = 65f, wbMode = WbMode.MANUAL,
        )
        val a = params.toFloatArray()
        assertEquals(1.5f, a[0], 0f)
        assertEquals(7000f, a[1], 0f)
        assertEquals(12f, a[2], 0f)
        assertEquals(20f, a[3], 0f)
        assertEquals(-30f, a[4], 0f)
        assertEquals(40f, a[5], 0f)
        assertEquals(10f, a[6], 0f)
        assertEquals(-15f, a[7], 0f)
        assertEquals(25f, a[8], 0f)
        assertEquals(35f, a[9], 0f)
        assertEquals(45f, a[10], 0f)
        assertEquals(55f, a[11], 0f)
        assertEquals(65f, a[12], 0f)
        assertEquals(0f, a[13], 0f)
    }

    @Test
    fun manualTemperatureAndTintSwitchMode() {
        val auto = EditParams.DEFAULT.withPreset(WbPreset.AUTO)
        assertEquals(WbMode.AUTO, auto.wbMode)
        val warm = auto.withManualTemperature(7000f)
        assertEquals(WbMode.MANUAL, warm.wbMode)
        assertEquals(7000f, warm.temperature, 0f)
        val tinted = warm.withManualTint(-20f)
        assertEquals(WbMode.MANUAL, tinted.wbMode)
        assertEquals(-20f, tinted.tint, 0f)
    }

    @Test
    fun presetSelectionAndApplication() {
        val daylight = EditParams.DEFAULT.withPreset(WbPreset.DAYLIGHT)
        assertEquals(WbMode.MANUAL, daylight.wbMode)
        assertEquals(5500f, daylight.temperature, 0f)
        assertTrue(daylight.isPresetSelected(WbPreset.DAYLIGHT))
        assertFalse(daylight.isPresetSelected(WbPreset.CLOUDY))
        assertTrue(EditParams.DEFAULT.isPresetSelected(WbPreset.AS_SHOT))

        val cloudy = daylight.withPreset(WbPreset.CLOUDY)
        assertEquals(6500f, cloudy.temperature, 0f)
        assertEquals(8f, cloudy.tint, 0f)
        assertTrue(cloudy.isPresetSelected(WbPreset.CLOUDY))
        assertTrue(cloudy.withPreset(WbPreset.AUTO).isPresetSelected(WbPreset.AUTO))
    }

    @Test
    fun exportSettingsKeepSeparateQualities() {
        val settings = ExportSettings().withQuality(ExportFormat.JPEG, 80)
            .withQuality(ExportFormat.HEIF, 70)
            .copy(format = ExportFormat.HEIF)
        assertEquals(80, settings.qualityFor(ExportFormat.JPEG))
        assertEquals(70, settings.qualityFor(ExportFormat.HEIF))
        assertEquals(70, settings.qualityFor(settings.format))
        assertEquals("jpg", ExportFormat.JPEG.extension)
        assertEquals("heif", ExportFormat.HEIF.extension)
    }
}
