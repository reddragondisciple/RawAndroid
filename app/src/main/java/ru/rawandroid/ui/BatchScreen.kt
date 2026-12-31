package ru.rawandroid.ui

import android.net.Uri
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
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
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.launch
import ru.rawandroid.R
import ru.rawandroid.RawApp
import ru.rawandroid.ui.components.AdjustmentPanel
import ru.rawandroid.ui.components.ExportControls
import ru.rawandroid.ui.components.HistogramView
import ru.rawandroid.ui.components.LoadingPane
import ru.rawandroid.ui.components.RawSnackbarHost
import ru.rawandroid.ui.components.ZoomableImage

@Composable
fun BatchScreen(
    uris: List<Uri>,
    names: List<String>,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val app = context.applicationContext as RawApp
    val controller = remember(uris) { BatchController(context, uris, names, scope) }
    DisposableEffect(controller) {
        onDispose { app.appScope.launch { controller.close() } }
    }
    val state = controller.state
    val snackbarHostState = remember { SnackbarHostState() }
    val doneTemplate = stringResource(R.string.batch_done)
    LaunchedEffect(state.finished) {
        if (state.finished) {
            snackbarHostState.showSnackbar(doneTemplate.format(state.doneCount, state.failedCount))
        }
    }

    Scaffold(
        containerColor = MaterialTheme.colorScheme.background,
        snackbarHost = { RawSnackbarHost(snackbarHostState) },
    ) { padding ->
        Column(Modifier.fillMaxSize().padding(padding)) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(56.dp)
                    .padding(start = 4.dp, end = 12.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                IconButton(onClick = onBack, enabled = !state.converting) {
                    Icon(
                        imageVector = Icons.AutoMirrored.Filled.ArrowBack,
                        contentDescription = stringResource(R.string.cd_back),
                    )
                }
                Column(Modifier.weight(1f)) {
                    Text(
                        text = stringResource(R.string.batch_title),
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.SemiBold,
                    )
                    Text(
                        text = stringResource(R.string.batch_files_count, state.items.size),
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }

            LazyColumn(
                modifier = Modifier.fillMaxSize(),
                contentPadding = PaddingValues(bottom = 24.dp),
            ) {
                item {
                    Box(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 12.dp)
                            .height(230.dp)
                            .clip(RoundedCornerShape(16.dp))
                            .background(Color.Black),
                    ) {
                        val preview = state.preview
                        val previewError = state.previewError
                        when {
                            state.previewLoading -> LoadingPane(
                                text = stringResource(R.string.batch_preview_loading),
                                modifier = Modifier.fillMaxSize(),
                            )
                            previewError != null -> Box(
                                modifier = Modifier.fillMaxSize().padding(16.dp),
                                contentAlignment = Alignment.Center,
                            ) {
                                Text(
                                    text = stringResource(R.string.batch_preview_failed, previewError),
                                    color = MaterialTheme.colorScheme.error,
                                    style = MaterialTheme.typography.bodySmall,
                                    textAlign = TextAlign.Center,
                                )
                            }
                            preview != null -> {
                                ZoomableImage(
                                    bitmap = preview,
                                    contentDescription = state.items.getOrNull(state.selectedIndex)?.name,
                                    modifier = Modifier.fillMaxSize(),
                                )
                                HistogramView(
                                    histogram = state.histogram,
                                    modifier = Modifier
                                        .align(Alignment.TopEnd)
                                        .padding(8.dp)
                                        .width(112.dp)
                                        .height(48.dp),
                                )
                            }
                        }
                    }
                }
                item { Spacer(Modifier.height(8.dp)) }
                item {
                    AdjustmentPanel(
                        params = state.params,
                        autoExposureEv = state.autoExposureEv,
                        onParamsChange = { p, fast -> controller.setParams(p, fast) },
                        onParamsCommit = { controller.commitParams() },
                        enabled = !state.converting,
                    )
                }
                item {
                    Column(Modifier.padding(horizontal = 16.dp, vertical = 10.dp)) {
                        Text(
                            text = stringResource(R.string.batch_settings_hint),
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                        Spacer(Modifier.height(8.dp))
                        ExportControls(
                            format = state.export.format,
                            jpegQuality = state.export.jpegQuality,
                            heifQuality = state.export.heifQuality,
                            enabled = !state.converting,
                            onFormatChange = {
                                controller.updateExport(state.export.copy(format = it))
                            },
                            onJpegQualityChange = {
                                controller.updateExport(state.export.copy(jpegQuality = it))
                            },
                            onHeifQualityChange = {
                                controller.updateExport(state.export.copy(heifQuality = it))
                            },
                        )
                    }
                }
                item {
                    Column(Modifier.padding(horizontal = 16.dp)) {
                        Button(
                            onClick = { controller.start() },
                            enabled = !state.converting && state.items.isNotEmpty(),
                            modifier = Modifier.fillMaxWidth().height(48.dp),
                            shape = RoundedCornerShape(14.dp),
                        ) {
                            if (state.converting) {
                                CircularProgressIndicator(
                                    modifier = Modifier.size(18.dp),
                                    strokeWidth = 2.dp,
                                    color = MaterialTheme.colorScheme.onPrimary,
                                )
                                Spacer(Modifier.width(10.dp))
                                Text(
                                    stringResource(
                                        R.string.batch_converting,
                                        (state.currentIndex + 1).coerceAtLeast(1),
                                        state.items.size,
                                    ),
                                )
                            } else {
                                Text(stringResource(R.string.batch_convert, state.items.size))
                            }
                        }
                        if (state.converting) {
                            Spacer(Modifier.height(8.dp))
                            val progress = if (state.items.isEmpty()) 0f
                            else (state.doneCount + state.failedCount).toFloat() / state.items.size
                            LinearProgressIndicator(
                                progress = { progress },
                                modifier = Modifier.fillMaxWidth(),
                            )
                        }
                    }
                }
                item {
                    Spacer(Modifier.height(10.dp))
                    HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant)
                    Spacer(Modifier.height(4.dp))
                }
                itemsIndexed(state.items, key = { _, item -> item.uri.toString() }) { index, item ->
                    BatchRow(
                        item = item,
                        selected = index == state.selectedIndex,
                        enabled = !state.converting,
                        onClick = { controller.select(index) },
                    )
                }
            }
        }
    }
}

@Composable
private fun BatchRow(
    item: BatchItem,
    selected: Boolean,
    enabled: Boolean,
    onClick: () -> Unit,
) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 12.dp, vertical = 2.dp)
            .clip(RoundedCornerShape(12.dp))
            .background(
                if (selected) MaterialTheme.colorScheme.surfaceContainerHigh else Color.Transparent,
            )
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Box(
            Modifier
                .width(4.dp)
                .height(28.dp)
                .clip(RoundedCornerShape(2.dp))
                .background(
                    if (selected) MaterialTheme.colorScheme.primary else Color.Transparent,
                ),
        )
        Spacer(Modifier.width(10.dp))
        Column(Modifier.weight(1f)) {
            Text(
                text = item.name,
                style = MaterialTheme.typography.bodyMedium,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            val status = item.status
            val statusText: String
            val statusColor: Color
            when (status) {
                BatchStatus.Pending -> {
                    statusText = stringResource(R.string.batch_status_pending)
                    statusColor = MaterialTheme.colorScheme.onSurfaceVariant
                }
                BatchStatus.Processing -> {
                    statusText = stringResource(R.string.batch_status_processing)
                    statusColor = MaterialTheme.colorScheme.primary
                }
                is BatchStatus.Done -> {
                    statusText = stringResource(R.string.batch_status_done)
                    statusColor = Color(0xFF6BD48A)
                }
                is BatchStatus.Failed -> {
                    statusText = stringResource(R.string.batch_status_failed, status.message)
                    statusColor = MaterialTheme.colorScheme.error
                }
            }
            Text(
                text = statusText,
                style = MaterialTheme.typography.labelSmall,
                color = statusColor,
                maxLines = 2,
                overflow = TextOverflow.Ellipsis,
            )
        }
        when (item.status) {
            BatchStatus.Processing -> CircularProgressIndicator(
                modifier = Modifier.size(18.dp),
                strokeWidth = 2.dp,
            )
            is BatchStatus.Done -> Icon(
                imageVector = Icons.Default.CheckCircle,
                contentDescription = null,
                tint = Color(0xFF6BD48A),
                modifier = Modifier.size(20.dp),
            )
            is BatchStatus.Failed -> Icon(
                imageVector = Icons.Default.Warning,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.error,
                modifier = Modifier.size(20.dp),
            )
            BatchStatus.Pending -> Unit
        }
    }
}
