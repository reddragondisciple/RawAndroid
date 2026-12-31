package ru.rawandroid.ui.components

import androidx.compose.animation.animateContentSize
import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import ru.rawandroid.R
import ru.rawandroid.model.EditParams
import ru.rawandroid.model.WbMode
import ru.rawandroid.model.WbPreset
import ru.rawandroid.model.isPresetSelected
import ru.rawandroid.model.withPreset
import java.util.Locale
import kotlin.math.roundToInt

private enum class EditCategory { LIGHT, COLOR, DETAIL }

@Composable
fun AdjustmentPanel(
    params: EditParams,
    autoExposureEv: Float,
    onParamsChange: (EditParams, Boolean) -> Unit,
    onParamsCommit: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
) {
    var category by remember { mutableStateOf(EditCategory.LIGHT) }
    val change: (EditParams, Boolean) -> Unit = { p, fast -> if (enabled) onParamsChange(p, fast) }
    val commit: () -> Unit = { if (enabled) onParamsCommit() }

    Column(
        modifier = modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(topStart = 20.dp, topEnd = 20.dp))
            .background(MaterialTheme.colorScheme.surface)
            .animateContentSize()
            .padding(horizontal = 12.dp, vertical = 8.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Row(
                modifier = Modifier.weight(1f),
                horizontalArrangement = Arrangement.spacedBy(5.dp),
            ) {
                CategoryChip(
                    label = stringResource(R.string.tab_light),
                    selected = category == EditCategory.LIGHT,
                    enabled = enabled,
                    onClick = { category = EditCategory.LIGHT },
                )
                CategoryChip(
                    label = stringResource(R.string.tab_color),
                    selected = category == EditCategory.COLOR,
                    enabled = enabled,
                    onClick = { category = EditCategory.COLOR },
                )
                CategoryChip(
                    label = stringResource(R.string.tab_detail),
                    selected = category == EditCategory.DETAIL,
                    enabled = enabled,
                    onClick = { category = EditCategory.DETAIL },
                )
            }
            TextButton(
                onClick = {
                    change(
                        params.copy(
                            exposure = autoExposureEv,
                            wbMode = WbMode.AUTO,
                            temperature = EditParams.TEMP_NEUTRAL,
                            tint = 0f,
                        ),
                        false,
                    )
                },
                enabled = enabled,
                contentPadding = PaddingValues(horizontal = 7.dp),
            ) {
                Text(
                    text = stringResource(R.string.editor_auto),
                    style = MaterialTheme.typography.labelMedium,
                )
            }
            TextButton(
                onClick = { change(EditParams.DEFAULT, false) },
                enabled = enabled && !params.isDefault,
                contentPadding = PaddingValues(horizontal = 7.dp),
            ) {
                Text(
                    text = stringResource(R.string.editor_reset),
                    style = MaterialTheme.typography.labelMedium,
                )
            }
        }
        when (category) {
            EditCategory.LIGHT -> LightControls(params, enabled, change, commit)
            EditCategory.COLOR -> ColorControls(params, enabled, change, commit)
            EditCategory.DETAIL -> DetailControls(params, enabled, change, commit)
        }
    }
}

@Composable
private fun CategoryChip(
    label: String,
    selected: Boolean,
    enabled: Boolean,
    onClick: () -> Unit,
) {
    PillChip(
        label = label,
        selected = selected,
        enabled = enabled,
        onClick = onClick,
        modifier = Modifier.padding(vertical = 2.dp),
    )
}

@Composable
private fun LightControls(
    params: EditParams,
    enabled: Boolean,
    change: (EditParams, Boolean) -> Unit,
    commit: () -> Unit,
) {
    ParamSlider(
        label = stringResource(R.string.param_exposure),
        value = params.exposure,
        valueRange = -4f..4f,
        valueText = String.format(Locale.US, "%+.1f EV", params.exposure),
        enabled = enabled,
        onChange = { change(params.copy(exposure = roundToStep(it, 0.1f)), true) },
        onCommit = commit,
    )
    SignedSlider(stringResource(R.string.param_contrast), params.contrast, enabled, commit) {
        change(params.copy(contrast = it), true)
    }
    SignedSlider(stringResource(R.string.param_highlights), params.highlights, enabled, commit) {
        change(params.copy(highlights = it), true)
    }
    SignedSlider(stringResource(R.string.param_shadows), params.shadows, enabled, commit) {
        change(params.copy(shadows = it), true)
    }
    SignedSlider(stringResource(R.string.param_whites), params.whites, enabled, commit) {
        change(params.copy(whites = it), true)
    }
    SignedSlider(stringResource(R.string.param_blacks), params.blacks, enabled, commit) {
        change(params.copy(blacks = it), true)
    }
}

@Composable
private fun ColorControls(
    params: EditParams,
    enabled: Boolean,
    change: (EditParams, Boolean) -> Unit,
    commit: () -> Unit,
) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .horizontalScroll(rememberScrollState())
            .padding(vertical = 4.dp),
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        WbPreset.entries.forEach { preset ->
            PillChip(
                label = stringResource(preset.labelRes()),
                selected = params.isPresetSelected(preset),
                enabled = enabled,
                onClick = { change(params.withPreset(preset), false) },
            )
        }
    }
    ParamSlider(
        label = stringResource(R.string.param_temperature),
        value = params.temperature,
        valueRange = EditParams.TEMP_MIN..EditParams.TEMP_MAX,
        valueText = "${(params.temperature / 10f).roundToInt() * 10} K",
        enabled = enabled,
        onChange = { change(params.withManualTemperature(roundToStep(it, 10f)), true) },
        onCommit = commit,
    )
    ParamSlider(
        label = stringResource(R.string.param_tint),
        value = params.tint,
        valueRange = -100f..100f,
        valueText = signedInt(params.tint),
        enabled = enabled,
        onChange = { change(params.withManualTint(it.roundToInt().toFloat()), true) },
        onCommit = commit,
    )
    SignedSlider(stringResource(R.string.param_saturation), params.saturation, enabled, commit) {
        change(params.copy(saturation = it), true)
    }
    SignedSlider(stringResource(R.string.param_vibrance), params.vibrance, enabled, commit) {
        change(params.copy(vibrance = it), true)
    }
}

@Composable
private fun DetailControls(
    params: EditParams,
    enabled: Boolean,
    change: (EditParams, Boolean) -> Unit,
    commit: () -> Unit,
) {
    UnsignedSlider(stringResource(R.string.param_sharpen), params.sharpen, enabled, commit) {
        change(params.copy(sharpen = it), true)
    }
    UnsignedSlider(stringResource(R.string.param_nr_luma), params.nrLuma, enabled, commit) {
        change(params.copy(nrLuma = it), true)
    }
    UnsignedSlider(stringResource(R.string.param_nr_chroma), params.nrChroma, enabled, commit) {
        change(params.copy(nrChroma = it), true)
    }
}

@Composable
private fun SignedSlider(
    label: String,
    value: Float,
    enabled: Boolean,
    commit: () -> Unit,
    onChange: (Float) -> Unit,
) {
    ParamSlider(
        label = label,
        value = value,
        valueRange = -100f..100f,
        valueText = signedInt(value),
        enabled = enabled,
        onChange = { onChange(it.roundToInt().toFloat()) },
        onCommit = commit,
    )
}

@Composable
private fun UnsignedSlider(
    label: String,
    value: Float,
    enabled: Boolean,
    commit: () -> Unit,
    onChange: (Float) -> Unit,
) {
    ParamSlider(
        label = label,
        value = value,
        valueRange = 0f..100f,
        valueText = value.roundToInt().toString(),
        enabled = enabled,
        onChange = { onChange(it.roundToInt().toFloat()) },
        onCommit = commit,
    )
}

private fun roundToStep(value: Float, step: Float): Float =
    (value / step).roundToInt() * step

private fun signedInt(value: Float): String {
    val i = value.roundToInt()
    return if (i > 0) "+$i" else i.toString()
}

private fun WbPreset.labelRes(): Int = when (this) {
    WbPreset.AS_SHOT -> R.string.wb_as_shot
    WbPreset.AUTO -> R.string.wb_auto
    WbPreset.DAYLIGHT -> R.string.wb_daylight
    WbPreset.CLOUDY -> R.string.wb_cloudy
    WbPreset.SHADE -> R.string.wb_shade
    WbPreset.TUNGSTEN -> R.string.wb_tungsten
    WbPreset.FLUORESCENT -> R.string.wb_fluorescent
}
