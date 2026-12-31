package ru.rawandroid.ui.components

import android.graphics.Bitmap
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Snackbar
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.BlendMode
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import ru.rawandroid.R
import ru.rawandroid.model.ExportFormat
import kotlin.math.max
import kotlin.math.roundToInt
import kotlin.math.sqrt

// ---------------------------------------------------------------------------
// Sliders and chips
// ---------------------------------------------------------------------------

@Composable
fun ParamSlider(
    label: String,
    value: Float,
    valueRange: ClosedFloatingPointRange<Float>,
    valueText: String,
    onChange: (Float) -> Unit,
    onCommit: () -> Unit,
    modifier: Modifier = Modifier,
    labelWidth: Int = 104,
    enabled: Boolean = true,
) {
    Row(
        modifier = modifier.fillMaxWidth().height(44.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            text = label,
            modifier = Modifier.width(labelWidth.dp),
            style = MaterialTheme.typography.labelMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
        Slider(
            value = value.coerceIn(valueRange.start, valueRange.endInclusive),
            onValueChange = onChange,
            onValueChangeFinished = onCommit,
            valueRange = valueRange,
            enabled = enabled,
            modifier = Modifier.weight(1f).height(36.dp),
            colors = SliderDefaults.colors(
                thumbColor = MaterialTheme.colorScheme.primary,
                activeTrackColor = MaterialTheme.colorScheme.primary,
                inactiveTrackColor = MaterialTheme.colorScheme.outline,
            ),
        )
        Text(
            text = valueText,
            modifier = Modifier.width(64.dp).padding(start = 6.dp),
            style = MaterialTheme.typography.labelMedium,
            textAlign = TextAlign.End,
            maxLines = 1,
        )
    }
}

@Composable
fun LoadingPane(text: String, modifier: Modifier = Modifier) {
    Column(
        modifier = modifier.fillMaxSize(),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        CircularProgressIndicator(
            color = MaterialTheme.colorScheme.primary,
            strokeWidth = 3.dp,
        )
        Spacer(Modifier.height(14.dp))
        Text(
            text = text,
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }
}

@Composable
fun ErrorPane(message: String, onBack: () -> Unit, modifier: Modifier = Modifier) {
    Column(
        modifier = modifier.fillMaxSize().padding(24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Icon(
            imageVector = Icons.Default.Warning,
            contentDescription = null,
            tint = MaterialTheme.colorScheme.error,
            modifier = Modifier.width(40.dp).height(40.dp),
        )
        Spacer(Modifier.height(10.dp))
        Text(
            text = stringResource(R.string.editor_error_title),
            style = MaterialTheme.typography.titleMedium,
            fontWeight = FontWeight.SemiBold,
        )
        Spacer(Modifier.height(6.dp))
        Text(
            text = message,
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            textAlign = TextAlign.Center,
        )
        Spacer(Modifier.height(16.dp))
        Button(onClick = onBack) {
            Text(stringResource(R.string.cd_back))
        }
    }
}

@Composable
fun PillChip(
    label: String,
    selected: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
) {
    val shape = RoundedCornerShape(50)
    Box(
        modifier = modifier
            .clip(shape)
            .background(
                if (selected) MaterialTheme.colorScheme.primary
                else MaterialTheme.colorScheme.surfaceVariant,
            )
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 12.dp, vertical = 7.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = label,
            style = MaterialTheme.typography.labelMedium,
            color = if (selected) MaterialTheme.colorScheme.onPrimary
            else MaterialTheme.colorScheme.onSurfaceVariant,
            fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
            maxLines = 1,
        )
    }
}

// ---------------------------------------------------------------------------
// Export controls (shared between export dialog and batch screen)
// ---------------------------------------------------------------------------

@Composable
fun ExportControls(
    format: ExportFormat,
    jpegQuality: Int,
    heifQuality: Int,
    enabled: Boolean,
    onFormatChange: (ExportFormat) -> Unit,
    onJpegQualityChange: (Int) -> Unit,
    onHeifQualityChange: (Int) -> Unit,
    modifier: Modifier = Modifier,
) {
    Column(modifier = modifier) {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            FormatButton(
                label = "JPEG",
                selected = format == ExportFormat.JPEG,
                enabled = enabled,
                onClick = { onFormatChange(ExportFormat.JPEG) },
                modifier = Modifier.weight(1f),
            )
            FormatButton(
                label = "HEIF",
                selected = format == ExportFormat.HEIF,
                enabled = enabled,
                onClick = { onFormatChange(ExportFormat.HEIF) },
                modifier = Modifier.weight(1f),
            )
        }
        Spacer(Modifier.height(8.dp))
        val quality = if (format == ExportFormat.JPEG) jpegQuality else heifQuality
        val range = if (format == ExportFormat.JPEG) 60f..100f else 40f..100f
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                text = stringResource(R.string.editor_quality),
                modifier = Modifier.width(104.dp),
                style = MaterialTheme.typography.labelMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Slider(
                value = quality.toFloat(),
                onValueChange = { v ->
                    if (format == ExportFormat.JPEG) onJpegQualityChange(v.roundToInt())
                    else onHeifQualityChange(v.roundToInt())
                },
                valueRange = range,
                enabled = enabled,
                modifier = Modifier.weight(1f).height(36.dp),
                colors = SliderDefaults.colors(
                    thumbColor = MaterialTheme.colorScheme.primary,
                    activeTrackColor = MaterialTheme.colorScheme.primary,
                    inactiveTrackColor = MaterialTheme.colorScheme.outline,
                ),
            )
            Text(
                text = quality.toString(),
                modifier = Modifier.width(44.dp),
                style = MaterialTheme.typography.labelMedium,
                textAlign = TextAlign.End,
            )
        }
    }
}

@Composable
private fun FormatButton(
    label: String,
    selected: Boolean,
    enabled: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Box(
        modifier = modifier
            .height(40.dp)
            .clip(RoundedCornerShape(12.dp))
            .background(
                if (selected) MaterialTheme.colorScheme.primary
                else MaterialTheme.colorScheme.surfaceVariant,
            )
            .clickable(enabled = enabled, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = label,
            style = MaterialTheme.typography.labelLarge,
            color = if (selected) MaterialTheme.colorScheme.onPrimary
            else MaterialTheme.colorScheme.onSurfaceVariant,
            fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
        )
    }
}

// ---------------------------------------------------------------------------
// Histogram
// ---------------------------------------------------------------------------

@Composable
fun HistogramView(histogram: IntArray?, modifier: Modifier = Modifier) {
    Box(
        modifier = modifier
            .clip(RoundedCornerShape(10.dp))
            .background(Color(0x99000000)),
    ) {
        if (histogram != null && histogram.size >= 1024) {
            Canvas(Modifier.fillMaxSize().padding(5.dp)) {
                val w = size.width
                val h = size.height
                var maxCount = 1f
                for (c in 0 until 3) {
                    for (i in 0 until 256) {
                        val v = histogram[c * 256 + i]
                        if (v > maxCount) maxCount = v.toFloat()
                    }
                }
                fun yFor(count: Int): Float {
                    val norm = sqrt((count / maxCount).coerceIn(0f, 1f))
                    return h - norm * h
                }
                fun buildPath(channel: Int): Path {
                    val path = Path()
                    path.moveTo(0f, h)
                    for (i in 0 until 256) {
                        path.lineTo((i / 255f) * w, yFor(histogram[channel * 256 + i]))
                    }
                    path.lineTo(w, h)
                    path.close()
                    return path
                }
                val colors = listOf(Color(0xFFFF5A5A), Color(0xFF56D36B), Color(0xFF5B9BFF))
                for (c in 0 until 3) {
                    drawPath(
                        path = buildPath(c),
                        color = colors[c].copy(alpha = 0.55f),
                        blendMode = BlendMode.Plus,
                    )
                }
                val lum = Path()
                lum.moveTo(0f, yFor(histogram[768]))
                for (i in 1 until 256) {
                    lum.lineTo((i / 255f) * w, yFor(histogram[768 + i]))
                }
                drawPath(
                    path = lum,
                    color = Color.White.copy(alpha = 0.6f),
                    style = Stroke(width = 1.2.dp.toPx()),
                )
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Zoomable image
// ---------------------------------------------------------------------------

class ZoomState {
    var scale by mutableFloatStateOf(1f)
    var offset by mutableStateOf(Offset.Zero)

    fun reset() {
        scale = 1f
        offset = Offset.Zero
    }
}

@Composable
fun rememberZoomState(): ZoomState = remember { ZoomState() }

@Composable
fun ZoomableImage(
    bitmap: Bitmap,
    contentDescription: String?,
    modifier: Modifier = Modifier,
    zoomState: ZoomState = rememberZoomState(),
) {
    var viewSize by remember { mutableStateOf(IntSize.Zero) }
    val imageBitmap = remember(bitmap) { bitmap.asImageBitmap() }
    Box(
        modifier = modifier
            .clipToBounds()
            .onSizeChanged { viewSize = it }
            .pointerInput(Unit) {
                detectTapGestures(
                    onDoubleTap = {
                        if (zoomState.scale > 1.01f) {
                            zoomState.reset()
                        } else {
                            zoomState.scale = 2.5f
                            zoomState.offset = Offset.Zero
                        }
                    },
                )
            }
            .pointerInput(viewSize) {
                detectTransformGestures { centroid, pan, gestureZoom, _ ->
                    val oldScale = zoomState.scale
                    val newScale = (oldScale * gestureZoom).coerceIn(1f, 6f)
                    val factor = newScale / oldScale
                    val center = Offset(viewSize.width / 2f, viewSize.height / 2f)
                    val c = centroid - center
                    var newOffset = Offset(
                        factor * zoomState.offset.x + c.x * (1f - factor) - pan.x,
                        factor * zoomState.offset.y + c.y * (1f - factor) - pan.y,
                    )
                    if (newScale <= 1.001f) {
                        newOffset = Offset.Zero
                    } else {
                        val maxX = max(0f, viewSize.width * (newScale - 1f) / 2f)
                        val maxY = max(0f, viewSize.height * (newScale - 1f) / 2f)
                        newOffset = Offset(
                            newOffset.x.coerceIn(-maxX, maxX),
                            newOffset.y.coerceIn(-maxY, maxY),
                        )
                    }
                    zoomState.scale = newScale
                    zoomState.offset = newOffset
                }
            },
        contentAlignment = Alignment.Center,
    ) {
        Image(
            bitmap = imageBitmap,
            contentDescription = contentDescription,
            contentScale = ContentScale.Fit,
            modifier = Modifier
                .fillMaxSize()
                .graphicsLayer {
                    scaleX = zoomState.scale
                    scaleY = zoomState.scale
                    translationX = zoomState.offset.x
                    translationY = zoomState.offset.y
                },
        )
    }
}

@Composable
fun RawSnackbarHost(hostState: SnackbarHostState, modifier: Modifier = Modifier) {
    SnackbarHost(hostState = hostState, modifier = modifier) { data ->
        Snackbar(
            snackbarData = data,
            shape = RoundedCornerShape(12.dp),
            containerColor = MaterialTheme.colorScheme.surfaceContainerHighest,
            contentColor = MaterialTheme.colorScheme.onSurface,
            actionColor = MaterialTheme.colorScheme.primary,
        )
    }
}
