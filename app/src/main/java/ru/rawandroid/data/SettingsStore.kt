package ru.rawandroid.data

import ru.rawandroid.model.EditParams
import ru.rawandroid.model.ExportSettings

/**
 * In-memory session settings shared between the editor and the batch screen.
 * The batch screen starts with the settings of the last edited photo.
 */
object SettingsStore {
    var params: EditParams = EditParams.DEFAULT
    var export: ExportSettings = ExportSettings()
}
