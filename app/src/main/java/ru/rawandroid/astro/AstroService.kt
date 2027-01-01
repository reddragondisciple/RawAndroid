package ru.rawandroid.astro

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.Uri
import android.os.Build
import android.os.IBinder
import android.os.ParcelFileDescriptor
import android.os.PowerManager
import android.util.Log
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import org.json.JSONArray
import org.json.JSONObject
import ru.rawandroid.MainActivity
import ru.rawandroid.R
import ru.rawandroid.engine.RawEngine
import ru.rawandroid.nativebridge.AstroCallback
import ru.rawandroid.nativebridge.AstroNative
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicLong

/**
 * Foreground service that runs the astro pipeline (astro-core via JNI) with a
 * progress notification, wake lock, cancellation and thermal-status monitoring.
 */
class AstroService : Service() {
    companion object {
        private const val TAG = "AstroService"
        const val CHANNEL_ID = "astro_processing"
        const val NOTIF_ID = 4201
        const val ACTION_START = "ru.rawandroid.astro.START"
        const val ACTION_CANCEL = "ru.rawandroid.astro.CANCEL"
        const val EXTRA_PAYLOAD = "payload"
        const val EXTRA_OUT_DIR = "out_dir"

        fun start(context: Context, payloadJson: String, outDir: String) {
            val intent = Intent(context, AstroService::class.java).apply {
                action = ACTION_START
                putExtra(EXTRA_PAYLOAD, payloadJson)
                putExtra(EXTRA_OUT_DIR, outDir)
            }
            ContextCompat.startForegroundService(context, intent)
        }

        fun cancel(context: Context) {
            val intent = Intent(context, AstroService::class.java).apply { action = ACTION_CANCEL }
            runCatching { context.startService(intent) }
            AstroNative.nativeCancel()
        }
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private var job: Job? = null
    private var wakeLock: PowerManager.WakeLock? = null
    private var thermalListener: PowerManager.OnThermalStatusChangedListener? = null
    private val thermalExecutor = Executors.newSingleThreadExecutor()
    private val lastNotifyMs = AtomicLong(0L)

    override fun onCreate() {
        super.onCreate()
        createChannel()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_CANCEL -> {
                AstroJobStore.state.value.let { st ->
                    if (st is AstroJobStatus.Running) {
                        AstroJobStore.state.value = st.copy(message = "cancelling")
                    }
                }
                AstroNative.nativeCancel()
                if (job == null) stopSelf()
                return START_NOT_STICKY
            }
            ACTION_START -> {
                val payload = intent.getStringExtra(EXTRA_PAYLOAD)
                val outDir = intent.getStringExtra(EXTRA_OUT_DIR)
                if (payload == null || outDir == null) {
                    stopSelf()
                    return START_NOT_STICKY
                }
                startForeground(buildNotification("Preparing…", 0, true))
                startJob(payload, outDir)
            }
            else -> stopSelf()
        }
        return START_NOT_STICKY
    }

    private fun startJob(payloadJson: String, outDir: String) {
        val startedAt = System.currentTimeMillis()
        AstroJobStore.clear()
        AstroJobStore.state.value = AstroJobStatus.Running(0, 0, 0, "preparing", startedAt)
        job?.cancel()
        job = scope.launch {
            val pm = getSystemService(PowerManager::class.java)
            val pfds = mutableListOf<ParcelFileDescriptor>()
            try {
                // Thermal monitoring (API 29+, minSdk 29).
                thermalListener = PowerManager.OnThermalStatusChangedListener { status ->
                    AstroJobStore.thermalStatus.value = status
                    AstroJobStore.thermalWarning.value = status >= PowerManager.THERMAL_STATUS_MODERATE
                    val st = AstroJobStore.state.value
                    if (st is AstroJobStatus.Running) {
                        notifyThrottled(
                            "${stageTitle(st.stage)}: ${progressPercent(st.done, st.total)}",
                            progressPercent(st.done, st.total),
                            st.total <= 0,
                            force = true,
                        )
                    }
                }
                thermalListener?.let { pm.addThermalStatusListener(thermalExecutor, it) }
                AstroJobStore.thermalStatus.value = pm.currentThermalStatus
                AstroJobStore.thermalWarning.value = pm.currentThermalStatus >= PowerManager.THERMAL_STATUS_MODERATE

                wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "RawAndroid:Astro").apply {
                    setReferenceCounted(false)
                    acquire(60 * 60 * 1000L)
                }

                val payload = JSONObject(payloadJson)
                val options = payload.getJSONObject("options")
                val framesIn = payload.getJSONArray("frames")
                val framesOut = JSONArray()
                val resolver = contentResolver
                for (i in 0 until framesIn.length()) {
                    val f = framesIn.getJSONObject(i)
                    val role = f.optString("role", "unknown")
                    val out = JSONObject()
                    if (role == "unknown") {
                        out.put("path", "/nonexistent/excluded")
                    } else {
                        val uri = Uri.parse(f.getString("uri"))
                        val pfd = resolver.openFileDescriptor(uri, "r")
                            ?: throw java.io.IOException("Cannot open ${f.optString("name", "file")}")
                        pfds.add(pfd)
                        out.put("path", "/proc/self/fd/${pfd.fd}")
                    }
                    out.put("name", f.optString("name"))
                    out.put("role", role)
                    out.put("panel", f.optInt("panel", 0))
                    out.put("camera", f.optString("camera"))
                    out.put("lens", f.optString("lens"))
                    out.put("iso", f.optDouble("iso", 0.0))
                    out.put("exposure", f.optDouble("exposure", 0.0))
                    out.put("aperture", f.optDouble("aperture", 0.0))
                    out.put("focal", f.optDouble("focal", 0.0))
                    out.put("timestamp", f.optLong("timestamp", 0L))
                    if (f.optBoolean("hasStats", false)) {
                        out.put("stats", JSONObject().put("median", f.optDouble("median", 0.0))
                            .put("p99", f.optDouble("p99", 0.0)))
                    }
                    framesOut.put(out)
                }
                val nativeInputs = JSONObject()
                    .put("name", payload.optString("name", "astro"))
                    .put("frames", framesOut)
                File(outDir).mkdirs()

                val callback = object : AstroCallback {
                    override fun onProgress(stage: Int, done: Int, total: Int, message: String) {
                        AstroJobStore.state.value = AstroJobStatus.Running(stage, done, total, message, startedAt)
                        val pct = progressPercent(done, total)
                        notifyThrottled("${stageTitle(stage)}: $pct%", pct, total <= 0)
                    }
                }
                var resultStr = AstroNative.nativeRun(
                    nativeInputs.toString(), options.toString(), outDir, callback,
                )
                val result = runCatching { JSONObject(resultStr) }.getOrElse {
                    JSONObject().put("ok", false).put("error", "bad native result: $resultStr")
                }
                if (result.optBoolean("ok", false)) {
                    // Cache the embedded JPEG of one stacked light next to the
                    // master so the result screen can compare stack vs single
                    // exposure (also after reopening a saved session).
                    val compare = payload.optJSONObject("compare")
                    if (compare != null) {
                        val compareUri = compare.optString("uri", "")
                        val compareName = compare.optString("name", "")
                        if (compareUri.isNotEmpty()) {
                            val thumb = runCatching {
                                RawEngine.loadThumbnail(applicationContext, Uri.parse(compareUri))
                            }.getOrNull()
                            if (thumb != null && thumb.isNotEmpty()) {
                                val dest = File(outDir, "single_light.jpg")
                                if (runCatching { dest.writeBytes(thumb) }.isSuccess) {
                                    result.put(
                                        "singleLight",
                                        JSONObject()
                                            .put("file", "single_light.jpg")
                                            .put("name", compareName)
                                            .put("source", "embedded_jpeg"),
                                    )
                                    resultStr = result.toString()
                                }
                            }
                        }
                    }
                    val masterJson = result.optString("masterJson")
                    val exportMaxEdge = result.optInt("exportMaxEdge", 0)
                    // Persist the completed master + summary so the result can
                    // be reopened/exported later without re-stacking.
                    val saved = runCatching {
                        AstroSessionStore.persist(applicationContext, File(outDir), resultStr, exportMaxEdge)
                    }.getOrNull()
                    AstroJobStore.state.value = if (saved != null) {
                        AstroJobStatus.Completed(
                            masterJson = saved.masterJson,
                            summaryJson = saved.summaryJson,
                            exportMaxEdge = saved.exportMaxEdge,
                        )
                    } else {
                        AstroJobStatus.Completed(
                            masterJson = masterJson,
                            summaryJson = resultStr,
                            exportMaxEdge = exportMaxEdge,
                        )
                    }
                } else {
                    AstroJobStore.state.value = AstroJobStatus.Failed(
                        error = result.optString("error", "processing failed"),
                        cancelled = result.optBoolean("cancelled", false),
                    )
                }
            } catch (t: Throwable) {
                Log.e(TAG, "Astro job failed", t)
                AstroJobStore.state.value = AstroJobStatus.Failed(t.message ?: "processing failed")
            } finally {
                for (p in pfds) runCatching { p.close() }
                thermalListener?.let { runCatching { pm.removeThermalStatusListener(it) } }
                thermalListener = null
                runCatching { wakeLock?.release() }
                wakeLock = null
                ServiceCompat.stopForeground(this@AstroService, ServiceCompat.STOP_FOREGROUND_REMOVE)
                getSystemService(NotificationManager::class.java).cancel(NOTIF_ID)
                stopSelf()
            }
        }
    }

    private fun progressPercent(done: Int, total: Int): Int =
        if (total > 0) (done.coerceIn(0, total) * 100 / total) else 0

    private fun stageTitle(stage: Int): String = when (stage) {
        0 -> "Calibrating"
        1 -> "Registering stars"
        2 -> "Stacking"
        3 -> "Blending HDR"
        else -> "Finishing"
    }

    private fun notifyThrottled(text: String, progress: Int, indeterminate: Boolean, force: Boolean = false) {
        val now = System.currentTimeMillis()
        val last = lastNotifyMs.get()
        if (!force && now - last < 400L) return
        if (!lastNotifyMs.compareAndSet(last, now) && !force) return
        val nm = getSystemService(NotificationManager::class.java)
        nm.notify(NOTIF_ID, buildNotification(text, progress, indeterminate))
    }

    private fun buildNotification(text: String, progress: Int, indeterminate: Boolean): Notification {
        val openIntent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
        val openPending = PendingIntent.getActivity(
            this, 0, openIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val cancelIntent = Intent(this, AstroService::class.java).apply { action = ACTION_CANCEL }
        val cancelPending = PendingIntent.getService(
            this, 1, cancelIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val builder = NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_stat_astro)
            .setContentTitle(getString(R.string.astro_notif_title))
            .setContentText(text)
            .setContentIntent(openPending)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setCategory(NotificationCompat.CATEGORY_PROGRESS)
            .addAction(0, getString(R.string.astro_cancel), cancelPending)
        if (indeterminate) {
            builder.setProgress(0, 0, true)
        } else {
            builder.setProgress(100, progress.coerceIn(0, 100), false)
        }
        return builder.build()
    }

    private fun startForeground(notification: Notification) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            ServiceCompat.startForeground(
                this, NOTIF_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC,
            )
        } else {
            startForeground(NOTIF_ID, notification)
        }
    }

    private fun createChannel() {
        val nm = getSystemService(NotificationManager::class.java)
        val channel = NotificationChannel(
            CHANNEL_ID,
            getString(R.string.astro_notif_channel),
            NotificationManager.IMPORTANCE_LOW,
        )
        channel.description = getString(R.string.astro_notif_channel_desc)
        nm.createNotificationChannel(channel)
    }

    override fun onDestroy() {
        thermalListener?.let {
            runCatching { getSystemService(PowerManager::class.java).removeThermalStatusListener(it) }
        }
        getSystemService(NotificationManager::class.java).cancel(NOTIF_ID)
        thermalExecutor.shutdown()
        scope.cancel()
        super.onDestroy()
    }
}
