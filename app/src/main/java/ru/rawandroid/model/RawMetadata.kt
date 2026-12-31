package ru.rawandroid.model

data class RawMetadata(
    val camera: String,
    val lens: String,
    val iso: String,
    val shutter: String,
    val aperture: String,
    val focal: String,
    val date: String,
    val dimensions: String,
    val megapixels: String,
    val rawDimensions: String,
    val make: String,
    val model: String,
) {
    /** "ISO 100 · 1/250 s · f/4.0 · 24 mm", skipping unknown fields. */
    val exposureSummary: String
        get() = listOf(iso, shutter, aperture, focal).filter { it.isNotBlank() }.joinToString(" · ")

    companion object {
        fun fromArray(a: Array<String>): RawMetadata = RawMetadata(
            camera = a.getOrElse(0) { "" },
            lens = a.getOrElse(1) { "" },
            iso = a.getOrElse(2) { "" },
            shutter = a.getOrElse(3) { "" },
            aperture = a.getOrElse(4) { "" },
            focal = a.getOrElse(5) { "" },
            date = a.getOrElse(6) { "" },
            dimensions = a.getOrElse(7) { "" },
            megapixels = a.getOrElse(8) { "" },
            rawDimensions = a.getOrElse(9) { "" },
            make = a.getOrElse(10) { "" },
            model = a.getOrElse(11) { "" },
        )
    }
}
