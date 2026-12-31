package ru.rawandroid.ui.theme

import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color

private val RawDarkColors = darkColorScheme(
    primary = Color(0xFFF5A524),
    onPrimary = Color(0xFF1B1300),
    primaryContainer = Color(0xFF4A3410),
    onPrimaryContainer = Color(0xFFFFDDA6),
    secondary = Color(0xFF8AB4F8),
    onSecondary = Color(0xFF0B1D3A),
    background = Color(0xFF0F1012),
    onBackground = Color(0xFFECEDEF),
    surface = Color(0xFF17181C),
    onSurface = Color(0xFFECEDEF),
    surfaceVariant = Color(0xFF23252B),
    onSurfaceVariant = Color(0xFFB4B8C2),
    outline = Color(0xFF3A3D46),
    outlineVariant = Color(0xFF2A2C33),
    error = Color(0xFFFF6B6B),
    onError = Color(0xFF2B0000),
    surfaceContainerLowest = Color(0xFF0F1012),
    surfaceContainerLow = Color(0xFF17181C),
    surfaceContainer = Color(0xFF1C1E23),
    surfaceContainerHigh = Color(0xFF22242A),
    surfaceContainerHighest = Color(0xFF2A2D34),
)

@Composable
fun RawTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = RawDarkColors) {
        Surface(
            modifier = Modifier.fillMaxSize(),
            color = MaterialTheme.colorScheme.background,
            contentColor = MaterialTheme.colorScheme.onBackground,
            content = content,
        )
    }
}
