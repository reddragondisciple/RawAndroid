package ru.rawandroid.model

enum class ExportFormat(val mime: String, val extension: String) {
    JPEG("image/jpeg", "jpg"),
    HEIF("image/heif", "heif"),
}

data class ExportSettings(
    val format: ExportFormat = ExportFormat.JPEG,
    val jpegQuality: Int = 92,
    val heifQuality: Int = 90,
) {
    fun qualityFor(format: ExportFormat): Int =
        if (format == ExportFormat.JPEG) jpegQuality else heifQuality

    fun withQuality(format: ExportFormat, quality: Int): ExportSettings =
        if (format == ExportFormat.JPEG) copy(jpegQuality = quality) else copy(heifQuality = quality)
}
