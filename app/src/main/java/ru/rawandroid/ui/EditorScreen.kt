package ru.rawandroid.ui

import android.net.Uri
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.Info
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.launch
import ru.rawandroid.R
import ru.rawandroid.RawApp
import ru.rawandroid.data.SettingsStore
import ru.rawandroid.engine.RawEngine
import ru.rawandroid.model.ExportFormat
import ru.rawandroid.model.RawMetadata
import ru.rawandroid.ui.components.AdjustmentPanel
import ru.rawandroid.ui.components.ErrorPane
import ru.rawandroid.ui.components.ExportControls
import ru.rawandroid.ui.components.HistogramView
import ru.rawandroid.ui.components.LoadingPane
import ru.rawandroid.ui.components.RawSnackbarHost
import ru.rawandroid.ui.components.ZoomableImage
import ru.rawandroid.ui.components.rememberZoomState

@Composable
fun EditorScreen(
    uri: Uri,
    displayName: String,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val app = context.applicationContext as RawApp
    val controller = remember(uri) { EditorController(context, uri, displayName, scope) }
    DisposableEffect(controller) {
        onDispose { app.appScope.launch { controller.close() } }
    }
    val state = controller.state
    val zoomState = rememberZoomState()
    LaunchedEffect(uri) { zoomState.reset() }
    LaunchedEffect(state.params) { SettingsStore.params = state.params }

    val snackbarHostState = remember { SnackbarHostState() }
    var showExport by remember { mutableStateOf(false) }
    var showInfo by remember { mutableStateOf(false) }
    val savedTemplate = stringResource(R.string.editor_saved)
    val failedTemplate = stringResource(R.string.editor_export_failed)

    Scaffold(
        containerColor = MaterialTheme.colorScheme.background,
        snackbarHost = { RawSnackbarHost(snackbarHostState) },
    ) { padding ->
        Column(Modifier.fillMaxSize().padding(padding)) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(56.dp)
                    .padding(start = 4.dp, end = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                IconButton(onClick = onBack) {
                    Icon(
                        imageVector = Icons.AutoMirrored.Filled.ArrowBack,
                        contentDescription = stringResource(R.string.cd_back),
                    )
                }
                Column(Modifier.weight(1f)) {
                    Text(
                        text = displayName,
                        style = MaterialTheme.typography.titleSmall,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    val camera = state.metadata?.camera
                    if (!camera.isNullOrBlank()) {
                        Text(
                            text = camera,
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                }
                if (state.preview != null) {
                    TextButton(
                        onClick = { controller.toggleOriginal() },
                        contentPadding = PaddingValues(horizontal = 8.dp),
                    ) {
                        Text(
                            text = stringResource(R.string.editor_compare),
                            style = MaterialTheme.typography.labelMedium,
                            color = if (state.showOriginal) MaterialTheme.colorScheme.primary
                            else MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                    IconButton(onClick = { showInfo = true }) {
                        Icon(
                            imageVector = Icons.Default.Info,
                            contentDescription = stringResource(R.string.editor_info),
                            tint = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
                Button(
                    onClick = { showExport = true },
                    enabled = state.preview != null && state.error == null && !state.exporting,
                    contentPadding = PaddingValues(horizontal = 14.dp),
                    modifier = Modifier.height(36.dp),
                ) {
                    Text(
                        text = stringResource(R.string.editor_export),
                        style = MaterialTheme.typography.labelMedium,
                    )
                }
            }

            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f)
                    .background(Color.Black),
            ) {
                val preview = state.preview
                when {
                    state.loading -> {
                        val thumbnail = state.thumbnail
                        if (thumbnail != null) {
                            Image(
                                bitmap = remember(thumbnail) { thumbnail.asImageBitmap() },
                                contentDescription = null,
                                contentScale = ContentScale.Fit,
                                modifier = Modifier.fillMaxSize(),
                            )
                            Box(
                                modifier = Modifier.fillMaxSize().background(Color(0x66000000)),
                                contentAlignment = Alignment.Center,
                            ) {
                                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                                    CircularProgressIndicator(color = MaterialTheme.colorScheme.primary)
                                    Spacer(Modifier.height(10.dp))
                                    Text(
                                        text = stringResource(R.string.editor_loading),
                                        style = MaterialTheme.typography.bodyMedium,
                                        color = Color.White,
                                    )
                                }
                            }
                        } else {
                            LoadingPane(
                                text = stringResource(R.string.editor_loading),
                                modifier = Modifier.fillMaxSize(),
                            )
                        }
                    }
                    state.error != null -> ErrorPane(
                        message = state.error,
                        onBack = onBack,
                        modifier = Modifier.fillMaxSize(),
                    )
                    preview != null -> {
                        ZoomableImage(
                            bitmap = preview,
                            contentDescription = displayName,
                            modifier = Modifier.fillMaxSize(),
                            zoomState = zoomState,
                        )
                        HistogramView(
                            histogram = state.histogram,
                            modifier = Modifier
                                .align(Alignment.TopEnd)
                                .padding(10.dp)
                                .width(132.dp)
                                .height(58.dp),
                        )
                        if (state.showOriginal) {
                            Text(
                                text = stringResource(R.string.editor_original_badge),
                                modifier = Modifier
                                    .align(Alignment.TopStart)
                                    .padding(10.dp)
                                    .clip(RoundedCornerShape(50))
                                    .background(Color(0x99000000))
                                    .padding(horizontal = 10.dp, vertical = 4.dp),
                                color = Color.White,
                                style = MaterialTheme.typography.labelSmall,
                            )
                        }
                    }
                }
            }

            if (state.error == null && state.preview != null) {
                AdjustmentPanel(
                    params = state.params,
                    autoExposureEv = state.autoExposureEv,
                    onParamsChange = { p, fast -> controller.setParams(p, fast) },
                    onParamsCommit = { controller.commitParams() },
                )
            }
        }
    }

    if (showExport && state.preview != null) {
        ExportDialog(
            state = state,
            onDismiss = {
                if (!state.exporting) {
                    showExport = false
                    controller.clearExportError()
                }
            },
            onExport = { format, quality ->
                SettingsStore.export = SettingsStore.export
                    .copy(format = format)
                    .withQuality(format, quality)
                controller.export(
                    format = format,
                    quality = quality,
                    onSuccess = { name ->
                        showExport = false
                        scope.launch {
                            snackbarHostState.showSnackbar(savedTemplate.format(name))
                        }
                    },
                    onError = { message ->
                        scope.launch {
                            snackbarHostState.showSnackbar(failedTemplate.format(message))
                        }
                    },
                )
            },
        )
    }

    if (showInfo) {
        InfoDialog(metadata = state.metadata, onDismiss = { showInfo = false })
    }
}

@Composable
private fun ExportDialog(
    state: EditorUiState,
    onDismiss: () -> Unit,
    onExport: (ExportFormat, Int) -> Unit,
) {
    var format by remember { mutableStateOf(SettingsStore.export.format) }
    var jpegQuality by remember { mutableStateOf(SettingsStore.export.jpegQuality) }
    var heifQuality by remember { mutableStateOf(SettingsStore.export.heifQuality) }

    AlertDialog(
        onDismissRequest = { if (!state.exporting) onDismiss() },
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
        title = { Text(stringResource(R.string.editor_export_title)) },
        text = {
            Column {
                ExportControls(
                    format = format,
                    jpegQuality = jpegQuality,
                    heifQuality = heifQuality,
                    enabled = !state.exporting,
                    onFormatChange = { format = it },
                    onJpegQualityChange = { jpegQuality = it },
                    onHeifQualityChange = { heifQuality = it },
                )
                Spacer(Modifier.height(10.dp))
                val size = state.fullSize
                if (size != null) {
                    val mp = state.metadata?.megapixels.orEmpty()
                    Text(
                        text = "${size.width} × ${size.height}" +
                            (if (mp.isNotBlank()) " · $mp" else "") +
                            " · ${format.extension.uppercase()}",
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                val exportError = state.exportError
                if (exportError != null) {
                    Spacer(Modifier.height(8.dp))
                    Text(
                        text = exportError,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.error,
                        maxLines = 3,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    onExport(format, if (format == ExportFormat.JPEG) jpegQuality else heifQuality)
                },
                enabled = !state.exporting,
            ) {
                if (state.exporting) {
                    CircularProgressIndicator(
                        modifier = Modifier.size(16.dp),
                        strokeWidth = 2.dp,
                        color = MaterialTheme.colorScheme.onPrimary,
                    )
                    Spacer(Modifier.width(8.dp))
                    Text(stringResource(R.string.editor_exporting))
                } else {
                    Text(stringResource(R.string.editor_export_action))
                }
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss, enabled = !state.exporting) {
                Text(stringResource(R.string.editor_cancel))
            }
        },
    )
}

@Composable
private fun InfoDialog(metadata: RawMetadata?, onDismiss: () -> Unit) {
    val dash = stringResource(R.string.meta_none)
    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
        title = { Text(stringResource(R.string.meta_title)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                if (metadata != null) {
                    InfoRow(stringResource(R.string.meta_camera), metadata.camera.ifBlank { dash })
                    if (metadata.lens.isNotBlank()) {
                        InfoRow(stringResource(R.string.meta_lens), metadata.lens)
                    }
                    InfoRow(
                        stringResource(R.string.meta_exposure),
                        metadata.exposureSummary.ifBlank { dash },
                    )
                    if (metadata.date.isNotBlank()) {
                        InfoRow(stringResource(R.string.meta_date), metadata.date)
                    }
                    InfoRow(
                        stringResource(R.string.meta_size),
                        "${metadata.dimensions} (${metadata.megapixels})",
                    )
                    InfoRow(stringResource(R.string.meta_raw), metadata.rawDimensions)
                }
                InfoRow(stringResource(R.string.meta_engine), RawEngine.version())
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(R.string.meta_close))
            }
        },
    )
}

@Composable
private fun InfoRow(label: String, value: String) {
    Column {
        Text(
            text = label,
            style = MaterialTheme.typography.labelSmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Text(
            text = value,
            style = MaterialTheme.typography.bodyMedium,
            fontWeight = FontWeight.Medium,
        )
    }
}
