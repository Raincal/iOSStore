package com.ipadownload.download

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.SystemClock
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.lifecycle.LifecycleService
import androidx.lifecycle.lifecycleScope
import com.ipadownload.IpaApp
import com.ipadownload.MainActivity
import com.ipadownload.R
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.launch

/**
 * Keeps environment preparation, parallel downloads and decryption running while the app
 * is in the background (otherwise Android freezes cached processes). Stops itself
 * when nothing is active.
 */
class DownloadService : LifecycleService() {
    private val notifications by lazy { getSystemService(NotificationManager::class.java) }

    override fun onCreate() {
        super.onCreate()
        notifications.createNotificationChannel(
            NotificationChannel(CHANNEL, getString(R.string.download_channel), NotificationManager.IMPORTANCE_LOW)
        )
        ServiceCompat.startForeground(
            this,
            NOTIFICATION_ID,
            build(emptyList()),
            if (Build.VERSION.SDK_INT >= 29) ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC else 0,
        )
        val graph = (application as IpaApp).graph
        lifecycleScope.launch {
            var lastNotifyAt = 0L
            var lastSignature = ""
            combine(graph.downloads.tasks, graph.environment.state, graph.iphoneKeyMaker.running) { tasks, environment, makingKey ->
                Triple(tasks, environment, makingKey)
            }
                .collectLatest { (tasks, environment, makingKey) ->
                    val running = tasks.filter { it.status == TaskStatus.Running || it.decryptState == DecryptState.Running }
                    val busy = makingKey || environment.running || tasks.any { it.active || it.decryptState == DecryptState.Running }
                    if (!busy) {
                        // Grace period so a follow-up task does not restart the service.
                        delay(1500)
                        stopSelf()
                        return@collectLatest
                    }
                    val queued = tasks.count { it.status == TaskStatus.Queued }
                    val signature = buildString {
                        append(makingKey)
                        append('|')
                        append(environment.running)
                        append('|')
                        append(queued)
                        for (task in running) {
                            append('|').append(task.id).append(':').append(task.stage)
                        }
                    }
                    val elapsed = SystemClock.elapsedRealtime() - lastNotifyAt
                    if (signature == lastSignature && elapsed < MIN_NOTIFY_INTERVAL_MS) {
                        delay(MIN_NOTIFY_INTERVAL_MS - elapsed)
                    }
                    val notification = if (running.isEmpty() && makingKey) {
                        buildIPhoneKey()
                    } else if (running.isEmpty() && environment.running) {
                        buildEnvironment(environment.transferred)
                    } else {
                        build(running, queued)
                    }
                    notifications.notify(NOTIFICATION_ID, notification)
                    lastNotifyAt = SystemClock.elapsedRealtime()
                    lastSignature = signature
                }
        }
    }

    private fun buildEnvironment(transferred: Long): Notification =
        NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentTitle(getString(R.string.setup_title_preparing))
            .setContentText(if (transferred > 0) getString(R.string.notif_env_downloading, formatBytes(transferred)) else getString(R.string.notif_env_verifying))
            .setProgress(0, 0, true)
            .setContentIntent(
                PendingIntent.getActivity(
                    this, 1, Intent(this, MainActivity::class.java),
                    PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
                )
            )
            .build()

    private fun buildIPhoneKey(): Notification =
        NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentTitle(getString(R.string.iphone_key_title))
            .setContentText(getString(R.string.iphone_key_notif))
            .setProgress(0, 0, true)
            .setContentIntent(
                PendingIntent.getActivity(
                    this, 2, Intent(this, MainActivity::class.java),
                    PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
                )
            )
            .build()

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        super.onStartCommand(intent, flags, startId)
        return START_NOT_STICKY
    }

    private fun build(running: List<DownloadTask>, queued: Int = 0): Notification {
        val open = PendingIntent.getActivity(
            this, 0,
            Intent(this, MainActivity::class.java).putExtra(MainActivity.EXTRA_TAB, "downloads"),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val builder = NotificationCompat.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(open)
        if (running.isEmpty()) {
            return builder
                .setContentTitle(getString(R.string.app_name))
                .setContentText(getString(R.string.setup_preparing_button))
                .setProgress(0, 0, true)
                .build()
        }
        if (running.size == 1) {
            val task = running.first()
            val progress = task.progress
            val text = buildString {
                append(stageLabelRes(task.stage).let { if (it == 0) task.stage else getString(it) })
                if (task.total > 0) append(" · ").append(formatBytes(task.completed)).append(" / ").append(formatBytes(task.total))
                if (queued > 0) append(getString(R.string.notif_queued_more, queued))
            }
            return builder
                .setContentTitle(task.name)
                .setContentText(text)
                .setProgress(100, ((progress ?: 0f) * 100).toInt(), progress == null)
                .build()
        }
        val sized = running.filter { it.stage == "Downloading" && it.total > 0 }
        val totalBytes = sized.sumOf { it.total }
        val completedBytes = sized.sumOf { it.completed.coerceAtMost(it.total) }
        val aggregateProgress = if (totalBytes > 0) (completedBytes.toFloat() / totalBytes).coerceIn(0f, 1f) else null
        val names = running.take(3).joinToString(" · ") { task ->
            val pct = task.progress?.takeIf { task.stage == "Downloading" }?.let { " ${(it * 100).toInt()}%" }.orEmpty()
            "${task.name}$pct"
        }
        val text = buildString {
            if (totalBytes > 0) {
                append(formatBytes(completedBytes)).append(" / ").append(formatBytes(totalBytes)).append(" · ")
            }
            append(names)
            if (queued > 0) append(getString(R.string.notif_queued_more, queued))
        }
        return builder
            .setContentTitle(getString(R.string.notif_parallel_title, running.size))
            .setContentText(text)
            .setProgress(100, ((aggregateProgress ?: 0f) * 100).toInt(), aggregateProgress == null)
            .build()
    }

    companion object {
        private const val CHANNEL = "downloads"
        private const val NOTIFICATION_ID = 42
        private const val MIN_NOTIFY_INTERVAL_MS = 400L

        fun start(context: android.content.Context) {
            runCatching {
                androidx.core.content.ContextCompat.startForegroundService(
                    context, Intent(context, DownloadService::class.java),
                )
            }
        }
    }
}

fun formatBytes(bytes: Long): String = when {
    bytes >= 1L shl 30 -> "%.2f GB".format(bytes / 1073741824.0)
    bytes >= 1L shl 20 -> "%.1f MB".format(bytes / 1048576.0)
    bytes >= 1L shl 10 -> "%.0f KB".format(bytes / 1024.0)
    else -> "$bytes B"
}
