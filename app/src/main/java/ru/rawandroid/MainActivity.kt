package ru.rawandroid

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import ru.rawandroid.ui.RawAppRoot
import ru.rawandroid.ui.theme.RawTheme

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // The app always uses a dark theme, so force light system bar icons.
        enableEdgeToEdge(
            statusBarStyle = SystemBarStyle.dark(android.graphics.Color.TRANSPARENT),
            navigationBarStyle = SystemBarStyle.dark(android.graphics.Color.TRANSPARENT),
        )
        val initialUri = intent?.takeIf { it.action == Intent.ACTION_VIEW }
            ?.dataString
            ?.let { Uri.parse(it) }
        setContent {
            RawTheme {
                RawAppRoot(initialUri)
            }
        }
    }
}
