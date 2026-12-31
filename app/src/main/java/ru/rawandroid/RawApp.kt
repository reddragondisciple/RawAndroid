package ru.rawandroid

import android.app.Application
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob

class RawApp : Application() {
    /** Outlives composables; used to close native sessions safely off the main thread. */
    val appScope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
}
