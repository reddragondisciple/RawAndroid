package ru.rawandroid.export

import android.content.ContentValues
import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import android.os.Environment
import android.provider.MediaStore
import androidx.heifwriter.HeifWriter
import ru.rawandroid.data.FileUtils
import ru.rawandroid.model.ExportFormat
import java.io.File
import java.io.FileOutputStream
import java.io.IOException

/**
 * Encodes a rendered bitmap to JPEG or HEIF and publishes it to
 * MediaStore (Pictures/RAW Converter). No storage permissions are required
 * on API 29+.
 */
object ImageExporter {
    private const val ALBUM_DIR = "RAW Converter"

    fun export(
        context: Context,
        bitmap: Bitmap,
        format: ExportFormat,
        quality: Int,
        baseName: String,
    ): Uri {
        val q = quality.coerceIn(1, 100)
        val tempFile = File(context.cacheDir, "export_tmp.${format.extension}")
        try {
            encodeToFile(tempFile, bitmap, format, q)
            return publish(context, tempFile, format, baseName)
        } finally {
            runCatching { tempFile.delete() }
        }
    }

    private fun encodeToFile(file: File, bitmap: Bitmap, format: ExportFormat, quality: Int) {
        if (file.exists()) file.delete()
        FileOutputStream(file).use { out ->
            when (format) {
                ExportFormat.JPEG -> {
                    if (!bitmap.compress(Bitmap.CompressFormat.JPEG, quality, out)) {
                        throw IOException("JPEG encoding failed")
                    }
                }
                ExportFormat.HEIF -> encodeHeif(file, bitmap, quality)
            }
            out.flush()
        }
        if (file.length() <= 0L) throw IOException("Encoder produced an empty file")
    }

    private fun encodeHeif(file: File, bitmap: Bitmap, quality: Int) {
        val writer = HeifWriter.Builder(
            file.absolutePath,
            bitmap.width,
            bitmap.height,
            HeifWriter.INPUT_MODE_BITMAP,
        )
            .setQuality(quality.coerceIn(1, 100))
            .setMaxImages(1)
            .build()
        try {
            writer.start()
            writer.addBitmap(bitmap)
            writer.stop(0L)
        } finally {
            writer.close()
        }
    }

    /** Publishes an already encoded file (e.g. TIFF from native code) to MediaStore. */
    fun publishFile(
        context: Context,
        file: File,
        mime: String,
        extension: String,
        baseName: String,
    ): Uri = publish(context, file, mime, extension, baseName)

    private fun publish(context: Context, file: File, format: ExportFormat, baseName: String): Uri =
        publish(context, file, format.mime, format.extension, baseName)

    private fun publish(context: Context, file: File, mime: String, extension: String, baseName: String): Uri {
        val resolver = context.contentResolver
        val displayName = "${FileUtils.sanitizeFileName(baseName)}.$extension"
        val values = ContentValues().apply {
            put(MediaStore.Images.Media.DISPLAY_NAME, displayName)
            put(MediaStore.Images.Media.MIME_TYPE, mime)
            put(MediaStore.Images.Media.RELATIVE_PATH, "${Environment.DIRECTORY_PICTURES}/$ALBUM_DIR")
            put(MediaStore.Images.Media.IS_PENDING, 1)
        }
        val collection = MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
        val uri = resolver.insert(collection, values)
            ?: throw IOException("Cannot create MediaStore entry")
        try {
            resolver.openOutputStream(uri)?.use { out ->
                file.inputStream().use { input -> input.copyTo(out) }
            } ?: throw IOException("Cannot open MediaStore output stream")
            val done = ContentValues().apply { put(MediaStore.Images.Media.IS_PENDING, 0) }
            resolver.update(uri, done, null, null)
            return uri
        } catch (t: Throwable) {
            runCatching { resolver.delete(uri, null, null) }
            throw t
        }
    }
}
