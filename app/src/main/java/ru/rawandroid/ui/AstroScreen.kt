package ru.rawandroid.ui

import android.Manifest
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.os.Build
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.systemBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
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
import androidx.core.content.ContextCompat
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import ru.rawandroid.R
import ru.rawandroid.astro.AstroController
import ru.rawandroid.astro.AstroFrameInfo
import ru.rawandroid.astro.AstroJobStatus
import ru.rawandroid.astro.AstroJobStore
import ru.rawandroid.astro.AstroRole
import ru.rawandroid.astro.AstroSessionInfo
import ru.rawandroid.astro.AstroSessionStore
import ru.rawandroid.data.FileUtils
import ru.rawandroid.export.ImageExporter
import ru.rawandroid.model.ExportFormat
import ru.rawandroid.nativebridge.AstroNative
import ru.rawandroid.ui.components.ExportControls
import ru.rawandroid.ui.components.HistogramView
import ru.rawandroid.ui.components.LoadingPane
import ru.rawandroid.ui.components.ParamSlider
import ru.rawandroid.ui.components.PillChip
import ru.rawandroid.ui.components.RawSnackbarHost
import ru.rawandroid.ui.components.ZoomableImage
import ru.rawandroid.ui.components.rememberZoomState
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.TimeUnit

private const val PREVIEW_MAX_EDGE = 1600

@Composable
fun AstroScreen(onBack: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val controller = remember { AstroController(context, scope) }
    val jobState by AstroJobStore.state.collectAsState()
    val thermalWarning by AstroJobStore.thermalWarning.collectAsState()

    val filePicker = rememberLauncherForActivityResult(
        ActivityResultContracts.OpenMultipleDocuments(),
    ) { uris ->
        if (uris.isNotEmpty()) controller.analyze(uris)
    }
    val permissionLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestPermission(),
    ) { _ ->
        controller.startProcessing()
    }
    fun startWithPermission() {
        if (Build.VERSION.SDK_INT >= 33 &&
            ContextCompat.checkSelfPermission(context, Manifest.permission.POST_NOTIFICATIONS) !=
            PackageManager.PERMISSION_GRANTED
        ) {
            permissionLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
        } else {
            controller.startProcessing()
        }
    }

    BackHandler(onBack = onBack)

    when (val state = jobState) {
        is AstroJobStatus.Running -> AstroProcessingView(
            state = state,
            thermalWarning = thermalWarning,
            onCancel = { controller.cancelProcessing() },
            onBack = onBack,
        )
        is AstroJobStatus.Completed -> AstroResultView(
            state = state,
            onBack = {
                AstroJobStore.clear()
                onBack()
            },
            onNewSession = { AstroJobStore.clear() },
        )
        is AstroJobStatus.Failed -> AstroFailedView(
            state = state,
            onDismiss = { AstroJobStore.clear() },
            onBack = {
                AstroJobStore.clear()
                onBack()
            },
        )
        AstroJobStatus.Idle -> AstroSetupView(
            controller = controller,
            onPickFiles = { filePicker.launch(arrayOf("*/*")) },
            onStart = { startWithPermission() },
            onOpenSession = { info ->
                AstroJobStore.state.value = AstroJobStatus.Completed(
                    masterJson = info.masterJson,
                    summaryJson = info.summaryJson,
                    exportMaxEdge = info.exportMaxEdge,
                )
            },
            onBack = onBack,
        )
    }
}

// ---------------------------------------------------------------- setup

@Composable
private fun AstroSetupView(
    controller: AstroController,
    onPickFiles: () -> Unit,
    onStart: () -> Unit,
    onOpenSession: (AstroSessionInfo) -> Unit,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val frames = controller.frames
    val groups = controller.groups
    val selected = controller.selectedGroupIds
    var showRoles by remember { mutableStateOf(true) }
    var sessions by remember { mutableStateOf<List<AstroSessionInfo>>(emptyList()) }
    var sessionsBytes by remember { mutableStateOf(0L) }
    var sessionsVersion by remember { mutableStateOf(0) }
    LaunchedEffect(sessionsVersion) {
        val loaded = withContext(Dispatchers.IO) {
            AstroSessionStore.list(context) to AstroSessionStore.totalBytes(context)
        }
        sessions = loaded.first
        sessionsBytes = loaded.second
    }
    val deleteSession: (AstroSessionInfo) -> Unit = { info ->
        scope.launch {
            withContext(Dispatchers.IO) { AstroSessionStore.delete(context, info.id) }
            sessionsVersion++
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(MaterialTheme.colorScheme.background)
            .systemBarsPadding(),
    ) {
        AstroTopBar(
            title = stringResource(R.string.astro_title),
            subtitle = stringResource(R.string.astro_subtitle),
            onBack = onBack,
        )
        when {
            controller.analyzing -> LoadingPane(
                text = stringResource(R.string.astro_analyzing),
                modifier = Modifier.fillMaxSize(),
            )
            frames.isEmpty() -> Column(
                modifier = Modifier
                    .fillMaxSize()
                    .verticalScroll(rememberScrollState())
                    .padding(20.dp),
            ) {
                Text(
                    text = stringResource(R.string.astro_select_hint),
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(18.dp))
                Button(
                    onClick = onPickFiles,
                    modifier = Modifier.fillMaxWidth().height(48.dp),
                ) {
                    Text(stringResource(R.string.astro_select_files))
                }
                val err = controller.scanError
                if (err != null) {
                    Spacer(Modifier.height(12.dp))
                    Text(
                        text = err,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.error,
                    )
                }
                Spacer(Modifier.height(18.dp))
                SavedSessionsCard(sessions, sessionsBytes, onOpenSession, deleteSession)
            }
            else -> Column(
                modifier = Modifier
                    .fillMaxSize()
                    .weight(1f)
                    .verticalScroll(rememberScrollState())
                    .padding(horizontal = 16.dp, vertical = 10.dp),
            ) {
                val lights = frames.count { it.role == AstroRole.Lights }
                val darks = frames.count { it.role == AstroRole.Darks }
                val flats = frames.count { it.role == AstroRole.Flats }
                val bias = frames.count { it.role == AstroRole.Bias }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(
                        text = stringResource(R.string.astro_summary, frames.size, lights, darks, flats, bias),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.weight(1f),
                    )
                    TextButton(onClick = onPickFiles) {
                        Text(stringResource(R.string.astro_change_files))
                    }
                }
                val err = controller.scanError
                if (err != null) {
                    Text(
                        text = err,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.error,
                        modifier = Modifier.padding(bottom = 8.dp),
                    )
                }

                val selectedLights = groups.filter { selected.contains(it.id) }.sumOf { it.frames.size }
                val calibFrames = frames.count { it.role == AstroRole.Darks || it.role == AstroRole.Flats || it.role == AstroRole.Bias }
                val totalCacheFrames = selectedLights + calibFrames
                val fast = controller.profile == "fast"
                val maxLike = controller.profile == "max" || controller.profile == "ultra"
                val perFrameMb = if (fast) 12 else 48
                val masterMb = if (fast) 24 else if (maxLike) 278 * controller.drizzleScale * controller.drizzleScale else 97
                val cacheMb = totalCacheFrames * perFrameMb + masterMb
                val backendFactor = if (controller.backend == "cpu") 1.6 else 1.0
                val medianFactor = if (controller.method == "median") 1.5 else 1.0
                val calibSec = totalCacheFrames * (if (fast) 0.12 else 0.27)
                val regSec = selectedLights * (if (fast) 0.03 else 0.16)
                val stackSec = if (fast) 0.25 else if (controller.profile == "ultra") 35.0 else if (medianFactor > 1.0) 3.0 else 2.0
                val developSec = if (fast) 0.7 else if (maxLike) 11.0 else 8.0
                val estSec = ((calibSec + regSec + stackSec + developSec) * backendFactor * medianFactor).toInt().coerceAtLeast(1)
                SectionCard(title = stringResource(R.string.astro_estimate_title)) {
                    Text(
                        text = stringResource(R.string.astro_estimate_text, estSec, cacheMb, masterMb),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                SectionCard(title = stringResource(R.string.astro_groups_title)) {
                    Text(
                        text = stringResource(R.string.astro_groups_hint),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    Spacer(Modifier.height(8.dp))
                    Row(
                        modifier = Modifier.horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        groups.forEach { g ->
                            PillChip(
                                label = "${g.label} · " + stringResource(R.string.astro_groups_count, g.frames.size),
                                selected = selected.contains(g.id),
                                onClick = { controller.toggleGroup(g.id) },
                            )
                        }
                    }
                }

                SectionCard(title = stringResource(R.string.astro_profile_title)) {
                    Row(
                        modifier = Modifier.horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        ProfileChip("fast", R.string.astro_profile_fast, controller.profile) { controller.selectProfile(it) }
                        ProfileChip("standard", R.string.astro_profile_standard, controller.profile) { controller.selectProfile(it) }
                        ProfileChip("max", R.string.astro_profile_max, controller.profile) { controller.selectProfile(it) }
                        ProfileChip("ultra", R.string.astro_profile_ultra, controller.profile) { controller.selectProfile(it) }
                    }
                    Spacer(Modifier.height(6.dp))
                    Text(
                        text = stringResource(
                            when (controller.profile) {
                                "fast" -> R.string.astro_profile_fast_desc
                                "max" -> R.string.astro_profile_max_desc
                                "ultra" -> R.string.astro_profile_ultra_desc
                                else -> R.string.astro_profile_standard_desc
                            }
                        ),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    if (controller.profile == "max" || controller.profile == "ultra") {
                        Spacer(Modifier.height(4.dp))
                        ParamSlider(
                            label = stringResource(R.string.astro_drizzle_pixfrac),
                            value = controller.drizzlePixfrac,
                            valueRange = 0.5f..0.95f,
                            valueText = String.format(Locale.US, "%.2f", controller.drizzlePixfrac),
                            onChange = { controller.selectDrizzlePixfrac(it) },
                            onCommit = {},
                        )
                        ParamSlider(
                            label = stringResource(R.string.astro_drizzle_sigma),
                            value = controller.drizzleSigma,
                            valueRange = 0f..5f,
                            valueText = String.format(Locale.US, "%.1f", controller.drizzleSigma),
                            onChange = { controller.selectDrizzleSigma(it) },
                            onCommit = {},
                        )
                        Row(
                            modifier = Modifier.horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            PillChip("1x", controller.drizzleScale == 1, { controller.selectDrizzleScale(1) })
                            PillChip("2x", controller.drizzleScale == 2, { controller.selectDrizzleScale(2) })
                            PillChip("GPU", controller.drizzleGpu, { controller.selectDrizzleGpu(!controller.drizzleGpu) })
                        }
                        Text(
                            text = stringResource(R.string.astro_drizzle_note),
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }

                SectionCard(title = stringResource(R.string.astro_backend_title)) {
                    Row(
                        modifier = Modifier.horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        listOf("auto" to "Auto", "vulkan" to "Vulkan", "gles" to "GLES", "cpu" to "CPU").forEach { (value, label) ->
                            PillChip(label = label, selected = controller.backend == value, onClick = { controller.selectBackend(value) })
                        }
                    }
                    Spacer(Modifier.height(6.dp))
                    Text(
                        text = controller.backendInfo,
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 2,
                        overflow = TextOverflow.Ellipsis,
                    )
                }

                SectionCard(title = stringResource(R.string.astro_method_title)) {
                    Row(
                        modifier = Modifier.horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        listOf("auto" to R.string.astro_method_auto, "mean" to R.string.astro_method_mean,
                            "sigma" to R.string.astro_method_sigma, "median" to R.string.astro_method_median)
                            .forEach { (value, res) ->
                                PillChip(
                                    label = stringResource(res),
                                    selected = controller.method == value,
                                    onClick = { controller.selectMethod(value) },
                                )
                            }
                    }
                    Spacer(Modifier.height(6.dp))
                    Text(
                        text = stringResource(R.string.astro_method_note),
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }

                SectionCard(title = stringResource(R.string.astro_roles_title)) {
                    Text(
                        text = stringResource(R.string.astro_roles_hint),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    Spacer(Modifier.height(6.dp))
                    frames.forEach { f ->
                        FrameRoleRow(frame = f, onClick = { controller.cycleRole(f.index) })
                    }
                }
                if (!controller.hasLights) {
                    Text(
                        text = stringResource(R.string.astro_no_lights),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.error,
                        modifier = Modifier.padding(top = 4.dp),
                    )
                }
                SavedSessionsCard(sessions, sessionsBytes, onOpenSession, deleteSession)
                Spacer(Modifier.height(90.dp))
            }
        }
        if (frames.isNotEmpty() && !controller.analyzing) {
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 16.dp, vertical = 10.dp),
            ) {
                Button(
                    onClick = onStart,
                    enabled = controller.hasLights && selected.isNotEmpty(),
                    modifier = Modifier.fillMaxWidth().height(50.dp),
                ) {
                    Text(stringResource(R.string.astro_start))
                }
            }
        }
    }
}

@Composable
private fun ProfileChip(value: String, labelRes: Int, current: String, onSelect: (String) -> Unit) {
    PillChip(label = stringResource(labelRes), selected = current == value, onClick = { onSelect(value) })
}

@Composable
private fun SectionCard(title: String, content: @Composable () -> Unit) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(vertical = 5.dp)
            .clip(RoundedCornerShape(16.dp))
            .background(MaterialTheme.colorScheme.surface)
            .padding(14.dp),
    ) {
        Text(
            text = title,
            style = MaterialTheme.typography.titleSmall,
            fontWeight = FontWeight.SemiBold,
        )
        Spacer(Modifier.height(8.dp))
        content()
    }
}

@Composable
private fun SavedSessionsCard(
    sessions: List<AstroSessionInfo>,
    totalBytes: Long,
    onOpen: (AstroSessionInfo) -> Unit,
    onDelete: (AstroSessionInfo) -> Unit,
) {
    SectionCard(title = stringResource(R.string.astro_saved_title)) {
        val totalMb = (totalBytes / (1024 * 1024)).toInt()
        Text(
            text = if (sessions.isEmpty()) stringResource(R.string.astro_saved_empty)
            else stringResource(R.string.astro_saved_summary, sessions.size, AstroSessionStore.MAX_SESSIONS, totalMb),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        if (sessions.isNotEmpty()) {
            Spacer(Modifier.height(6.dp))
            val fmt = remember { SimpleDateFormat("dd.MM HH:mm", Locale.getDefault()) }
            sessions.forEach { info ->
                val date = fmt.format(Date(info.createdAtMs))
                val profile = info.profile.ifBlank { "—" }
                val mb = (info.sizeBytes / (1024 * 1024)).toInt()
                Row(
                    modifier = Modifier.fillMaxWidth().padding(vertical = 2.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Column(Modifier.weight(1f)) {
                        Text(
                            text = info.label.ifBlank { stringResource(R.string.astro_saved_title) } + " · " + date,
                            style = MaterialTheme.typography.bodyMedium,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        Text(
                            text = "$profile · ${info.framesUsed} · ${String.format(Locale.US, "%.1f", info.totalSec)} s · $mb MB",
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    TextButton(onClick = { onOpen(info) }) {
                        Text(stringResource(R.string.astro_saved_open), style = MaterialTheme.typography.labelMedium)
                    }
                    TextButton(onClick = { onDelete(info) }) {
                        Text(
                            stringResource(R.string.astro_saved_delete),
                            style = MaterialTheme.typography.labelMedium,
                            color = MaterialTheme.colorScheme.error,
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun FrameRoleRow(frame: AstroFrameInfo, onClick: () -> Unit) {
    val (roleText, roleColor) = when (frame.role) {
        AstroRole.Lights -> stringResource(R.string.astro_role_lights) to MaterialTheme.colorScheme.primary
        AstroRole.Darks -> stringResource(R.string.astro_role_darks) to MaterialTheme.colorScheme.secondary
        AstroRole.Flats -> stringResource(R.string.astro_role_flats) to MaterialTheme.colorScheme.tertiary
        AstroRole.Bias -> stringResource(R.string.astro_role_bias) to MaterialTheme.colorScheme.outline
        AstroRole.Exclude -> stringResource(R.string.astro_role_exclude) to MaterialTheme.colorScheme.error
    }
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(8.dp))
            .clickable(onClick = onClick)
            .padding(vertical = 6.dp, horizontal = 2.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text(
                text = frame.name,
                style = MaterialTheme.typography.bodyMedium,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            val exp = if (frame.exposure < 1f && frame.exposure > 0f)
                "1/${(1f / frame.exposure).toInt()}s" else String.format(Locale.US, "%.1fs", frame.exposure)
            Text(
                text = "$exp · ISO ${frame.iso.toInt()} · ${frame.camera}",
                style = MaterialTheme.typography.labelSmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
        Spacer(Modifier.width(8.dp))
        Text(
            text = roleText,
            style = MaterialTheme.typography.labelMedium,
            color = Color.White,
            modifier = Modifier
                .clip(RoundedCornerShape(50))
                .background(roleColor)
                .padding(horizontal = 10.dp, vertical = 4.dp),
        )
    }
}

// ---------------------------------------------------------------- processing

@Composable
private fun AstroProcessingView(
    state: AstroJobStatus.Running,
    thermalWarning: Boolean,
    onCancel: () -> Unit,
    onBack: () -> Unit,
) {
    val now by produceState(System.currentTimeMillis(), state.startedAtMs) {
        while (true) {
            value = System.currentTimeMillis()
            delay(1000)
        }
    }
    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(MaterialTheme.colorScheme.background)
            .systemBarsPadding(),
    ) {
        AstroTopBar(title = stringResource(R.string.astro_processing_title), subtitle = null, onBack = onBack)
        Column(
            modifier = Modifier.fillMaxSize().padding(24.dp),
            verticalArrangement = Arrangement.Center,
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            CircularProgressIndicator(color = MaterialTheme.colorScheme.primary)
            Spacer(Modifier.height(18.dp))
            Text(
                text = stageLabel(state.stage),
                style = MaterialTheme.typography.titleMedium,
                fontWeight = FontWeight.SemiBold,
            )
            Spacer(Modifier.height(10.dp))
            if (state.total > 0) {
                val fraction = (state.done.toFloat() / state.total.toFloat()).coerceIn(0f, 1f)
                LinearProgressIndicator(
                    progress = { fraction },
                    modifier = Modifier.fillMaxWidth().height(8.dp).clip(RoundedCornerShape(4.dp)),
                )
                Spacer(Modifier.height(8.dp))
                Text(
                    text = "${(fraction * 100).toInt()}%  (${state.done}/${state.total})",
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            } else {
                LinearProgressIndicator(modifier = Modifier.fillMaxWidth().height(8.dp).clip(RoundedCornerShape(4.dp)))
            }
            Spacer(Modifier.height(8.dp))
            Text(
                text = state.message,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 2,
                overflow = TextOverflow.Ellipsis,
            )
            val sec = ((now - state.startedAtMs) / 1000).coerceAtLeast(0)
            Spacer(Modifier.height(4.dp))
            Text(
                text = String.format(Locale.US, "%d:%02d", sec / 60, sec % 60),
                style = MaterialTheme.typography.labelMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            if (thermalWarning) {
                Spacer(Modifier.height(16.dp))
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(12.dp))
                        .background(MaterialTheme.colorScheme.errorContainer)
                        .padding(12.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Icon(Icons.Default.Warning, contentDescription = null, tint = MaterialTheme.colorScheme.error)
                    Spacer(Modifier.width(10.dp))
                    Text(
                        text = stringResource(R.string.astro_thermal_warning),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onErrorContainer,
                    )
                }
            }
            Spacer(Modifier.height(18.dp))
            Text(
                text = stringResource(R.string.astro_processing_background),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(18.dp))
            TextButton(onClick = onCancel, enabled = state.message != "cancelling") {
                Text(
                    text = if (state.message == "cancelling") stringResource(R.string.astro_cancelling)
                    else stringResource(R.string.astro_cancel),
                    color = MaterialTheme.colorScheme.error,
                )
            }
        }
    }
}

@Composable
private fun stageLabel(stage: Int): String = stringResource(
    when (stage) {
        0 -> R.string.astro_stage_calibration
        1 -> R.string.astro_stage_registration
        2 -> R.string.astro_stage_stacking
        3 -> R.string.astro_stage_hdr
        else -> R.string.astro_stage_finishing
    }
)

// ---------------------------------------------------------------- failed

@Composable
private fun AstroFailedView(
    state: AstroJobStatus.Failed,
    onDismiss: () -> Unit,
    onBack: () -> Unit,
) {
    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(MaterialTheme.colorScheme.background)
            .systemBarsPadding(),
    ) {
        AstroTopBar(
            title = stringResource(if (state.cancelled) R.string.astro_cancelled else R.string.astro_failed_title),
            subtitle = null,
            onBack = onBack,
        )
        Column(
            modifier = Modifier.fillMaxSize().padding(28.dp),
            verticalArrangement = Arrangement.Center,
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Icon(
                imageVector = Icons.Default.Warning,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.error,
                modifier = Modifier.size(42.dp),
            )
            Spacer(Modifier.height(12.dp))
            Text(
                text = if (state.cancelled) stringResource(R.string.astro_processing_background) else state.error,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(18.dp))
            Button(onClick = onDismiss) { Text(stringResource(R.string.astro_ok)) }
        }
    }
}

// ---------------------------------------------------------------- result

private data class RenderResult(val bitmap: Bitmap?, val histogram: IntArray?, val error: String?)

private fun developOptionsJson(
    wb: String,
    stretch: String,
    asinhK: Float,
    mtfMidtone: Float,
    ghsD: Float,
    ghsSp: Float,
    ghsB: Float,
    dbe: Boolean,
    sharpen: Float,
    sharpenWide: Float,
    localContrast: Float,
    starSharpen: Float,
    lumaDenoise: Float,
    chromaDenoise: Float,
    saturation: Float,
    maskSensitivity: Float,
    showMasks: Boolean,
): String =
    JSONObject()
        .put("wb", wb)
        .put("stretch", stretch)
        .put("asinhK", asinhK.toDouble())
        .put("mtf", mtfMidtone.toDouble())
        .put("ghs_d", ghsD.toDouble())
        .put("ghs_sp", ghsSp.toDouble())
        .put("ghs_b", ghsB.toDouble())
        .put("dbe", dbe)
        .put("sharpen", sharpen.toDouble())
        .put("sharpen_wide", sharpenWide.toDouble())
        .put("local_contrast", localContrast.toDouble())
        .put("star_sharpen", starSharpen.toDouble())
        .put("luma", lumaDenoise.toDouble())
        .put("chroma", chromaDenoise.toDouble())
        .put("saturation", saturation.toDouble())
        .put("mask_sensitivity", maskSensitivity.toDouble())
        .put("show_masks", showMasks)
        .toString()

private fun renderDevelop(masterJson: String, maxEdge: Int, optionsJson: String): RenderResult {
    val size = AstroNative.nativeDevelopInfo(masterJson, maxEdge)
    if (size.size < 2 || size[0] <= 0 || size[1] <= 0) {
        return RenderResult(null, null, AstroNative.nativeLastError().ifBlank { "invalid output size" })
    }
    val bmp = Bitmap.createBitmap(size[0], size[1], Bitmap.Config.ARGB_8888)
    val hist = IntArray(1024)
    val rc = AstroNative.nativeDevelopToBitmap(masterJson, optionsJson, maxEdge, bmp, hist)
    if (rc != 0) {
        bmp.recycle()
        return RenderResult(null, null, AstroNative.nativeLastError().ifBlank { "develop failed" })
    }
    return RenderResult(bmp, hist, null)
}

@Composable
private fun MaskLegendRow(color: Color, text: String) {
    Row(
        modifier = Modifier.padding(top = 4.dp).width(320.dp),
        verticalAlignment = Alignment.Top,
    ) {
        Box(
            modifier = Modifier
                .padding(top = 3.dp)
                .size(10.dp)
                .clip(RoundedCornerShape(2.dp))
                .background(color),
        )
        Spacer(Modifier.width(6.dp))
        Text(
            text = text,
            style = MaterialTheme.typography.labelSmall,
            color = Color.White,
        )
    }
}

@Composable
private fun AstroResultView(
    state: AstroJobStatus.Completed,
    onBack: () -> Unit,
    onNewSession: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val snackbar = remember { SnackbarHostState() }
    val zoomState = rememberZoomState()
    var preview by remember { mutableStateOf<Bitmap?>(null) }
    var histogram by remember { mutableStateOf<IntArray?>(null) }
    var wb by remember { mutableStateOf("neutral") }
    var stretch by remember { mutableStateOf("auto") }
    var asinhK by remember { mutableFloatStateOf(15f) }
    var mtfMidtone by remember { mutableFloatStateOf(0.30f) }
    var ghsD by remember { mutableFloatStateOf(1.5f) }
    var ghsSp by remember { mutableFloatStateOf(0.025f) }
    var ghsB by remember { mutableFloatStateOf(2.0f) }
    var dbe by remember { mutableStateOf(true) }
    var sharpen by remember { mutableFloatStateOf(2.0f) }
    var sharpenWide by remember { mutableFloatStateOf(0.35f) }
    var localContrast by remember { mutableFloatStateOf(0.28f) }
    var starSharpen by remember { mutableFloatStateOf(0.4f) }
    var lumaDenoise by remember { mutableFloatStateOf(1.0f) }
    var chromaDenoise by remember { mutableFloatStateOf(1.0f) }
    var saturation by remember { mutableFloatStateOf(1.15f) }
    var maskSensitivity by remember { mutableFloatStateOf(1.0f) }
    var showMasks by remember { mutableStateOf(false) }
    var detailPanel by remember { mutableStateOf(false) }
    var rendering by remember { mutableStateOf(false) }
    var previewError by remember { mutableStateOf<String?>(null) }
    var showExport by remember { mutableStateOf(false) }
    var exportError by remember { mutableStateOf<String?>(null) }
    val summary = remember(state.summaryJson) { runCatching { JSONObject(state.summaryJson) }.getOrNull() }
    val singleLightInfo = remember(summary) { summary?.optJSONObject("singleLight") }
    val singleLightName = singleLightInfo?.optString("name", "").orEmpty()
    val singleLightFile = remember(singleLightInfo, state.masterJson) {
        val file = singleLightInfo?.optString("file", "").orEmpty()
        if (file.isEmpty()) null
        else java.io.File(java.io.File(state.masterJson).parentFile, file)
    }
    var compareSingle by remember { mutableStateOf(false) }
    var singleLight by remember { mutableStateOf<Bitmap?>(null) }
    LaunchedEffect(singleLightFile?.absolutePath) {
        val f = singleLightFile
        singleLight = if (f != null && f.isFile) {
            withContext(Dispatchers.IO) {
                runCatching { android.graphics.BitmapFactory.decodeFile(f.absolutePath) }.getOrNull()
            }
        } else null
    }
    val savedTemplate = stringResource(R.string.editor_saved)
    val failedTemplate = stringResource(R.string.editor_export_failed)

    val previewOptionsJson = developOptionsJson(
        wb, stretch, asinhK, mtfMidtone, ghsD, ghsSp, ghsB, dbe,
        sharpen, sharpenWide, localContrast, starSharpen, lumaDenoise, chromaDenoise,
        saturation, maskSensitivity, showMasks,
    )
    val exportOptionsJson = developOptionsJson(
        wb, stretch, asinhK, mtfMidtone, ghsD, ghsSp, ghsB, dbe,
        sharpen, sharpenWide, localContrast, starSharpen, lumaDenoise, chromaDenoise,
        saturation, maskSensitivity, false,
    )
    LaunchedEffect(state.masterJson, previewOptionsJson) {
        if (preview != null) delay(150)
        rendering = true
        previewError = null
        val res = withContext(Dispatchers.IO) {
            renderDevelop(state.masterJson, PREVIEW_MAX_EDGE, previewOptionsJson)
        }
        rendering = false
        if (res.bitmap != null) {
            preview = res.bitmap
            histogram = res.histogram
            zoomState.reset()
        } else {
            previewError = res.error
        }
    }
    DisposableEffect(Unit) {
        onDispose { preview?.recycle() }
    }

    val backendName = summary?.optString("backend")?.ifBlank { "?" } ?: "?"
    val framesUsed = remember(summary) {
        val arr = summary?.optJSONArray("groups")
        if (arr != null) {
            var total = 0
            for (i in 0 until arr.length()) total += arr.optJSONObject(i)?.optInt("frames_used", 0) ?: 0
            total
        } else 0
    }
    val totalSec = summary?.optJSONObject("timings")?.optDouble("total_s", 0.0) ?: 0.0
    val profileName = summary?.optString("profile") ?: ""

    Scaffold(
        containerColor = MaterialTheme.colorScheme.background,
        snackbarHost = { RawSnackbarHost(snackbar) },
    ) { padding ->
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding)
                .systemBarsPadding(),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth().height(56.dp).padding(start = 4.dp, end = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                IconButton(onClick = onBack) {
                    Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = stringResource(R.string.cd_back))
                }
                Column(Modifier.weight(1f)) {
                    Text(
                        text = stringResource(R.string.astro_result_title),
                        style = MaterialTheme.typography.titleSmall,
                        fontWeight = FontWeight.SemiBold,
                    )
                    Text(
                        text = stringResource(
                            R.string.astro_result_info,
                            backendName,
                            framesUsed,
                            String.format(Locale.US, "%.1f s", totalSec),
                            profileName,
                        ),
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                TextButton(onClick = onNewSession, contentPadding = PaddingValues(horizontal = 8.dp)) {
                    Text(stringResource(R.string.astro_new_session), style = MaterialTheme.typography.labelMedium)
                }
                Button(
                    onClick = { showExport = true; exportError = null },
                    enabled = preview != null,
                    contentPadding = PaddingValues(horizontal = 14.dp),
                    modifier = Modifier.height(36.dp),
                ) {
                    Text(stringResource(R.string.editor_export), style = MaterialTheme.typography.labelMedium)
                }
            }
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f)
                    .background(Color.Black),
            ) {
                val bmp = preview
                val singleBmp = singleLight
                if (compareSingle && singleBmp != null) {
                    ZoomableImage(
                        bitmap = singleBmp,
                        contentDescription = stringResource(R.string.astro_compare_single),
                        modifier = Modifier.fillMaxSize(),
                        zoomState = zoomState,
                    )
                    Text(
                        text = stringResource(
                            R.string.astro_compare_single_badge,
                            singleLightName.ifBlank { "RAW" },
                        ),
                        modifier = Modifier
                            .align(Alignment.BottomStart)
                            .padding(10.dp)
                            .clip(RoundedCornerShape(50))
                            .background(Color(0xCC000000))
                            .padding(horizontal = 10.dp, vertical = 6.dp),
                        color = Color.White,
                        style = MaterialTheme.typography.labelSmall,
                    )
                } else if (bmp != null) {
                    ZoomableImage(
                        bitmap = bmp,
                        contentDescription = stringResource(R.string.astro_result_title),
                        modifier = Modifier.fillMaxSize(),
                        zoomState = zoomState,
                    )
                    HistogramView(
                        histogram = histogram,
                        modifier = Modifier.align(Alignment.TopEnd).padding(10.dp).width(132.dp).height(58.dp),
                    )
                } else {
                    LoadingPane(
                        text = previewError ?: stringResource(R.string.astro_preview_rendering),
                        modifier = Modifier.fillMaxSize(),
                    )
                }
                if (singleBmp != null) {
                    val showing = compareSingle
                    Box(
                        modifier = Modifier
                            .align(Alignment.TopStart)
                            .padding(10.dp)
                            .clip(RoundedCornerShape(50))
                            .background(
                                if (showing) MaterialTheme.colorScheme.primary
                                else Color(0xAA000000),
                            )
                            .clickable {
                                compareSingle = !compareSingle
                                zoomState.reset()
                            }
                            .padding(horizontal = 12.dp, vertical = 7.dp),
                    ) {
                        Text(
                            text = stringResource(R.string.astro_compare_single),
                            style = MaterialTheme.typography.labelMedium,
                            fontWeight = if (showing) FontWeight.SemiBold else FontWeight.Normal,
                            color = if (showing) MaterialTheme.colorScheme.onPrimary else Color.White,
                        )
                    }
                }
                if (!compareSingle && rendering && bmp != null) {
                    Row(
                        modifier = Modifier
                            .align(Alignment.BottomStart)
                            .padding(10.dp)
                            .clip(RoundedCornerShape(50))
                            .background(Color(0xAA000000))
                            .padding(horizontal = 10.dp, vertical = 6.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        CircularProgressIndicator(modifier = Modifier.size(14.dp), strokeWidth = 2.dp, color = Color.White)
                        Spacer(Modifier.width(8.dp))
                        Text(
                            text = stringResource(R.string.astro_preview_rendering),
                            style = MaterialTheme.typography.labelSmall,
                            color = Color.White,
                        )
                    }
                }
                if (!compareSingle && showMasks && bmp != null) {
                    Column(
                        modifier = Modifier
                            .align(Alignment.BottomStart)
                            .padding(10.dp)
                            .clip(RoundedCornerShape(10.dp))
                            .background(Color(0xCC000000))
                            .padding(horizontal = 10.dp, vertical = 8.dp),
                    ) {
                        Text(
                            text = stringResource(R.string.astro_mask_legend_title),
                            style = MaterialTheme.typography.labelMedium,
                            fontWeight = FontWeight.SemiBold,
                            color = Color.White,
                        )
                        MaskLegendRow(Color(0xFF33F23A), stringResource(R.string.astro_mask_legend_galaxy))
                        MaskLegendRow(Color(0xFF4D8CFF), stringResource(R.string.astro_mask_legend_stars))
                        MaskLegendRow(Color(0xFF9AA0A6), stringResource(R.string.astro_mask_legend_sky))
                    }
                }
            }
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .background(MaterialTheme.colorScheme.surface)
                    .padding(horizontal = 14.dp, vertical = 8.dp),
            ) {
                Row(
                    modifier = Modifier.horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    PillChip(stringResource(R.string.astro_wb_neutral), wb == "neutral", { wb = "neutral" })
                    PillChip(stringResource(R.string.astro_wb_camera), wb == "camera", { wb = "camera" })
                    PillChip(stringResource(R.string.astro_wb_none), wb == "none", { wb = "none" })
                    Spacer(Modifier.width(8.dp))
                    PillChip(stringResource(R.string.astro_stretch_auto), stretch == "auto", { stretch = "auto" })
                    PillChip("MTF", stretch == "mtf", { stretch = "mtf" })
                    PillChip("GHS", stretch == "ghs", { stretch = "ghs" })
                    PillChip(stringResource(R.string.astro_stretch_linear), stretch == "linear", { stretch = "linear" })
                    Spacer(Modifier.width(8.dp))
                    PillChip(stringResource(R.string.astro_dbe), dbe, { dbe = !dbe })
                    Spacer(Modifier.width(8.dp))
                    PillChip(stringResource(R.string.astro_masks_panel), detailPanel, { detailPanel = !detailPanel })
                    PillChip(stringResource(R.string.astro_show_masks), showMasks, { showMasks = !showMasks })
                }
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .heightIn(max = 260.dp)
                        .verticalScroll(rememberScrollState()),
                ) {
                if (stretch == "mtf") {
                    ParamSlider(
                        label = stringResource(R.string.astro_mtf),
                        value = mtfMidtone,
                        valueRange = 0.05f..0.70f,
                        valueText = String.format(Locale.US, "%.2f", mtfMidtone),
                        onChange = { mtfMidtone = it },
                        onCommit = {},
                    )
                } else if (stretch == "ghs") {
                    ParamSlider(
                        label = stringResource(R.string.astro_ghs_d),
                        value = ghsD,
                        valueRange = 0.1f..3.0f,
                        valueText = String.format(Locale.US, "%.2f", ghsD),
                        onChange = { ghsD = it },
                        onCommit = {},
                    )
                    ParamSlider(
                        label = stringResource(R.string.astro_ghs_sp),
                        value = ghsSp,
                        valueRange = 0.01f..0.40f,
                        valueText = String.format(Locale.US, "%.2f", ghsSp),
                        onChange = { ghsSp = it },
                        onCommit = {},
                    )
                    ParamSlider(
                        label = stringResource(R.string.astro_ghs_b),
                        value = ghsB,
                        valueRange = 0.5f..8.0f,
                        valueText = String.format(Locale.US, "%.1f", ghsB),
                        onChange = { ghsB = it },
                        onCommit = {},
                    )
                } else {
                    ParamSlider(
                        label = stringResource(R.string.astro_asinh),
                        value = asinhK,
                        valueRange = 5f..60f,
                        valueText = String.format(Locale.US, "%.0f", asinhK),
                        onChange = { asinhK = it },
                        onCommit = {},
                        enabled = stretch == "auto",
                    )
                }
                if (detailPanel) {
                    ParamSlider(
                        label = stringResource(R.string.astro_sharpen_galaxy),
                        value = sharpen,
                        valueRange = 0f..4f,
                        valueText = String.format(Locale.US, "%.2f", sharpen),
                        onChange = { sharpen = it },
                        onCommit = {},
                    )
                    ParamSlider(
                        label = stringResource(R.string.astro_sharpen_wide),
                        value = sharpenWide,
                        valueRange = 0f..1.5f,
                        valueText = String.format(Locale.US, "%.2f", sharpenWide),
                        onChange = { sharpenWide = it },
                        onCommit = {},
                    )
                    ParamSlider(
                        label = stringResource(R.string.astro_local_contrast),
                        value = localContrast,
                        valueRange = 0f..1.0f,
                        valueText = String.format(Locale.US, "%.2f", localContrast),
                        onChange = { localContrast = it },
                        onCommit = {},
                    )
                    ParamSlider(
                        label = stringResource(R.string.astro_star_sharpen),
                        value = starSharpen,
                        valueRange = 0f..1.5f,
                        valueText = String.format(Locale.US, "%.2f", starSharpen),
                        onChange = { starSharpen = it },
                        onCommit = {},
                    )
                    ParamSlider(
                        label = stringResource(R.string.astro_mask_sensitivity),
                        value = maskSensitivity,
                        valueRange = 0.5f..2.0f,
                        valueText = String.format(Locale.US, "%.2f", maskSensitivity),
                        onChange = { maskSensitivity = it },
                        onCommit = {},
                    )
                    ParamSlider(
                        label = stringResource(R.string.astro_luma_denoise),
                        value = lumaDenoise,
                        valueRange = 0f..1.0f,
                        valueText = String.format(Locale.US, "%.2f", lumaDenoise),
                        onChange = { lumaDenoise = it },
                        onCommit = {},
                    )
                    ParamSlider(
                        label = stringResource(R.string.astro_chroma_denoise),
                        value = chromaDenoise,
                        valueRange = 0f..1.0f,
                        valueText = String.format(Locale.US, "%.2f", chromaDenoise),
                        onChange = { chromaDenoise = it },
                        onCommit = {},
                    )
                    ParamSlider(
                        label = stringResource(R.string.astro_saturation),
                        value = saturation,
                        valueRange = 0.5f..2.0f,
                        valueText = String.format(Locale.US, "%.2f", saturation),
                        onChange = { saturation = it },
                        onCommit = {},
                    )
                }
                }
            }
        }
    }

    if (showExport) {
        AstroExportDialog(
            exportError = exportError,
            onDismiss = { showExport = false },
            onExport = { formatName, quality ->
                scope.launch {
                    exportError = null
                    val res = withContext(Dispatchers.IO) {
                        runCatching {
                            val base = "Astro_" + java.text.SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US)
                                .format(java.util.Date())
                            if (formatName == "tiff") {
                                val tmp = java.io.File(context.cacheDir, "astro_export.tif")
                                try {
                                    val rc = AstroNative.nativeAstroExportTiff(
                                        state.masterJson, exportOptionsJson, state.exportMaxEdge,
                                        tmp.absolutePath,
                                    )
                                    if (rc != 0) {
                                        throw java.io.IOException(
                                            AstroNative.nativeLastError().ifBlank { "TIFF export failed" }
                                        )
                                    }
                                    val uri = ImageExporter.publishFile(context, tmp, "image/tiff", "tif", base)
                                    FileUtils.displayName(context, uri)
                                } finally {
                                    runCatching { tmp.delete() }
                                }
                            } else {
                                val r = renderDevelop(state.masterJson, state.exportMaxEdge, exportOptionsJson)
                                val bmp = r.bitmap ?: throw java.io.IOException(r.error ?: "render failed")
                                try {
                                    val fmt = if (formatName == "heif") ExportFormat.HEIF else ExportFormat.JPEG
                                    val uri = ImageExporter.export(context, bmp, fmt, quality, base)
                                    FileUtils.displayName(context, uri)
                                } finally {
                                    bmp.recycle()
                                }
                            }
                        }
                    }
                    res.onSuccess { savedName ->
                        showExport = false
                        snackbar.showSnackbar(savedTemplate.format(savedName))
                    }.onFailure { err ->
                        exportError = err.message ?: "export failed"
                        snackbar.showSnackbar(failedTemplate.format(exportError ?: ""))
                    }
                }
            },
        )
    }
}

@Composable
private fun AstroExportDialog(
    exportError: String?,
    onDismiss: () -> Unit,
    onExport: (String, Int) -> Unit,
) {
    var format by remember { mutableStateOf("jpeg") }
    var jpegQuality by remember { mutableFloatStateOf(92f) }
    var heifQuality by remember { mutableFloatStateOf(90f) }
    var exporting by remember { mutableStateOf(false) }
    AlertDialog(
        onDismissRequest = { if (!exporting) onDismiss() },
        containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
        title = { Text(stringResource(R.string.editor_export_title)) },
        text = {
            Column {
                Row(
                    modifier = Modifier.horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    PillChip("JPEG", format == "jpeg", { format = "jpeg" }, enabled = !exporting)
                    PillChip("HEIF", format == "heif", { format = "heif" }, enabled = !exporting)
                    PillChip(stringResource(R.string.astro_tiff), format == "tiff", { format = "tiff" }, enabled = !exporting)
                }
                Spacer(Modifier.height(8.dp))
                when (format) {
                    "jpeg", "heif" -> {
                        val isJpeg = format == "jpeg"
                        val quality = if (isJpeg) jpegQuality else heifQuality
                        ParamSlider(
                            label = stringResource(R.string.editor_quality),
                            value = quality,
                            valueRange = if (isJpeg) 60f..100f else 40f..100f,
                            valueText = String.format(Locale.US, "%.0f", quality),
                            onChange = { if (isJpeg) jpegQuality = it else heifQuality = it },
                            onCommit = {},
                            enabled = !exporting,
                        )
                    }
                    else -> {
                        Text(
                            text = stringResource(R.string.astro_tiff_note),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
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
                    exporting = true
                    val q = when (format) {
                        "jpeg" -> jpegQuality.toInt()
                        "heif" -> heifQuality.toInt()
                        else -> 100
                    }
                    onExport(format, q)
                },
                enabled = !exporting,
            ) {
                if (exporting) {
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
            TextButton(onClick = onDismiss, enabled = !exporting) {
                Text(stringResource(R.string.editor_cancel))
            }
        },
    )
    LaunchedEffect(exportError) {
        if (exportError != null) exporting = false
    }
}

@Composable
private fun AstroTopBar(title: String, subtitle: String?, onBack: () -> Unit) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .height(56.dp)
            .padding(start = 4.dp, end = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        IconButton(onClick = onBack) {
            Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = stringResource(R.string.cd_back))
        }
        Column(Modifier.weight(1f)) {
            Text(
                text = title,
                style = MaterialTheme.typography.titleMedium,
                fontWeight = FontWeight.SemiBold,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            if (!subtitle.isNullOrBlank()) {
                Text(
                    text = subtitle,
                    style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}
