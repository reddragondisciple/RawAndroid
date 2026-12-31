package ru.rawandroid.astro

import kotlinx.coroutines.flow.MutableStateFlow

sealed interface AstroJobStatus {
    data object Idle : AstroJobStatus
    data class Running(
        val stage: Int,
        val done: Int,
        val total: Int,
        val message: String,
        val startedAtMs: Long,
    ) : AstroJobStatus
    data class Completed(
        val masterJson: String,
        val summaryJson: String,
        val exportMaxEdge: Int,
    ) : AstroJobStatus
    data class Failed(val error: String, val cancelled: Boolean = false) : AstroJobStatus
}

object AstroJobStore {
    val state = MutableStateFlow<AstroJobStatus>(AstroJobStatus.Idle)
    /** PowerManager.THERMAL_STATUS_* (0 = none). */
    val thermalStatus = MutableStateFlow(0)
    val thermalWarning = MutableStateFlow(false)

    fun clear() {
        state.value = AstroJobStatus.Idle
        thermalWarning.value = false
    }
}
