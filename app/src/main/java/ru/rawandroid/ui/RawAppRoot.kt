package ru.rawandroid.ui

import android.content.Intent
import android.net.Uri
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import ru.rawandroid.data.FileUtils
import ru.rawandroid.data.RecentFilesStore

sealed interface Screen {
    data object Home : Screen
    data class Editor(val uri: String, val name: String) : Screen
    data class Batch(val uris: List<String>, val names: List<String>) : Screen
    data object Astro : Screen
}

@Composable
fun RawAppRoot(initialUri: Uri?) {
    val context = LocalContext.current
    val recentsStore = remember { RecentFilesStore(context) }
    var recents by remember { mutableStateOf(recentsStore.load()) }
    var screen by remember { mutableStateOf<Screen>(Screen.Home) }

    fun openUri(uri: Uri, persist: Boolean) {
        val name = FileUtils.displayName(context, uri)
        if (persist) {
            val ok = runCatching {
                context.contentResolver.takePersistableUriPermission(
                    uri, Intent.FLAG_GRANT_READ_URI_PERMISSION,
                )
            }.isSuccess
            if (ok) {
                recentsStore.add(uri, name)
                recents = recentsStore.load()
            }
        }
        screen = Screen.Editor(uri.toString(), name)
    }

    val singlePicker = rememberLauncherForActivityResult(
        ActivityResultContracts.OpenDocument(),
    ) { uri ->
        if (uri != null) openUri(uri, persist = true)
    }
    val batchPicker = rememberLauncherForActivityResult(
        ActivityResultContracts.OpenMultipleDocuments(),
    ) { uris ->
        if (uris.isNotEmpty()) {
            val names = mutableListOf<String>()
            uris.forEach { uri ->
                runCatching {
                    context.contentResolver.takePersistableUriPermission(
                        uri, Intent.FLAG_GRANT_READ_URI_PERMISSION,
                    )
                }
                names += FileUtils.displayName(context, uri)
            }
            screen = Screen.Batch(uris.map { it.toString() }, names)
        }
    }

    var initialHandled by remember { mutableStateOf(false) }
    LaunchedEffect(Unit) {
        if (!initialHandled && initialUri != null) {
            initialHandled = true
            openUri(initialUri, persist = false)
        }
    }

    BackHandler(enabled = screen != Screen.Home) {
        screen = Screen.Home
    }

    when (val s = screen) {
        Screen.Home -> HomeScreen(
            recents = recents,
            onOpenSingle = { singlePicker.launch(arrayOf("*/*")) },
            onOpenBatch = { batchPicker.launch(arrayOf("*/*")) },
            onOpenRecent = { file -> openUri(Uri.parse(file.uri), persist = false) },
            onRemoveRecent = { file ->
                recentsStore.remove(file.uri)
                recents = recentsStore.load()
            },
            onOpenAstro = { screen = Screen.Astro },
        )
        is Screen.Editor -> EditorScreen(
            uri = Uri.parse(s.uri),
            displayName = s.name,
            onBack = { screen = Screen.Home },
        )
        is Screen.Batch -> BatchScreen(
            uris = s.uris.map { Uri.parse(it) },
            names = s.names,
            onBack = { screen = Screen.Home },
        )
        Screen.Astro -> AstroScreen(onBack = { screen = Screen.Home })
    }
}
