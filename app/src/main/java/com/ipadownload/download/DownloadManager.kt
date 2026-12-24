package com.ipadownload.download

import android.content.Context
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.os.Build
import android.util.Log
import androidx.core.app.NotificationCompat
import com.ipadownload.core.Engine
import com.ipadownload.core.EngineEvent
import com.ipadownload.core.EngineException
import com.ipadownload.core.ErrorFormatter
import com.ipadownload.data.Settings
import com.ipadownload.idroid.IDroid
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.drop
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.serialization.builtins.ListSerializer
import kotlinx.serialization.json.Json
import java.io.File
import java.util.UUID

sealed interface EnqueueResult {
    data class Started(val task: DownloadTask) : EnqueueResult
    data class AlreadyActive(val task: DownloadTask) : EnqueueResult
    data class AlreadyDownloaded(val task: DownloadTask) : EnqueueResult
}

/**
 * Persistent parallel download queue:
 *   Up to [Settings.maxConcurrentDownloads] Store downloads run in parallel
 *   (license if needed, SINF + iTunesMetadata patching, resume).
 *   As soon as a network download finishes, its download slot is handed off to the
 *   next queued task while inspection and serialized FairPlay decryption complete.
 * A foreground [DownloadService] keeps the process alive while work is pending.
 */
class DownloadManager(
    private val context: Context,
    private val engine: Engine,
    private val settings: Settings,
) {
    private val json = Json { ignoreUnknownKeys = true; encodeDefaults = true }
    private val storeFile = File(context.filesDir, "downloads.json")
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private val lock = Any()
    private val decryptMutex = Mutex()
    private val manualDecryptJobs = mutableMapOf<String, Job>()

    private val _tasks = MutableStateFlow(load())
    val tasks: StateFlow<List<DownloadTask>> = _tasks.asStateFlow()

    private val coordinator = ParallelDownloadCoordinator(
        scope = scope,
        lock = lock,
        maxConcurrentDownloads = { settings.maxConcurrentDownloads.value },
        pickNextQueued = { activeIds ->
            _tasks.value.lastOrNull { it.status == TaskStatus.Queued && it.id !in activeIds }?.id
        },
        onStart = { id ->
            _tasks.update { list ->
                list.map {
                    if (it.id == id) {
                        it.copy(status = TaskStatus.Running, stage = "Preparing", completed = 0, total = 0, error = null)
                    } else {
                        it
                    }
                }
            }
            persist()
        },
        runDownload = { id -> downloadFromStore(id) },
        runPostDownload = { id -> inspectAndDecrypt(id) },
        onCancelled = { id ->
            update(id) {
                if (it.status == TaskStatus.Running) {
                    it.copy(
                        status = TaskStatus.Cancelled,
                        stage = "",
                        decryptState = if (it.decryptState == DecryptState.Running) DecryptState.Pending else it.decryptState,
                        finishedAt = now(),
                    )
                } else {
                    it
                }
            }
        },
        onError = { id, error -> handleFailure(id, error) },
    )

    /**
     * Downloads live in internal app storage (full POSIX semantics for the engine's
     * file handling); they reach iDroid and other apps through the FileProvider.
     */
    val root: File
        get() = File(context.filesDir, "downloads").apply { mkdirs() }

    init {
        // Work interrupted by process death resumes (the engine resumes partial transfers).
        _tasks.update { list ->
            list.map {
                when {
                    it.status == TaskStatus.Running -> it.copy(
                        status = TaskStatus.Queued,
                        stage = "Queued",
                        decryptState = if (it.decryptState == DecryptState.Running) DecryptState.Pending else it.decryptState,
                    )
                    it.decryptState == DecryptState.Running -> it.copy(
                        decryptState = DecryptState.Pending,
                        stage = "",
                    )
                    else -> it
                }
            }
        }
        persist()
        scope.launch {
            settings.maxConcurrentDownloads.drop(1).collect {
                if (_tasks.value.any { it.status == TaskStatus.Queued }) {
                    startService()
                    coordinator.dispatch()
                }
            }
        }
        if (_tasks.value.any { it.active }) {
            startService()
            coordinator.dispatch()
        }
    }

    fun enqueue(
        appId: Long,
        bundleId: String,
        name: String,
        icon: String?,
        version: String,
        externalVersionId: String = "",
    ): EnqueueResult {
        val result = synchronized(lock) {
            when (val existing = DownloadMatcher.stateFor(_tasks.value, appId, bundleId, version, externalVersionId)) {
                is AppDownloadState.Queued -> return@synchronized EnqueueResult.AlreadyActive(existing.task)
                is AppDownloadState.Downloading -> return@synchronized EnqueueResult.AlreadyActive(existing.task)
                is AppDownloadState.Downloaded -> return@synchronized EnqueueResult.AlreadyDownloaded(existing.task)
                AppDownloadState.Idle -> Unit
            }
            val reusable = DownloadMatcher.findReusableInactive(_tasks.value, appId, bundleId, version, externalVersionId)
            val task = if (reusable != null) {
                reusable.copy(
                    name = name.ifBlank { reusable.name },
                    icon = icon ?: reusable.icon,
                    version = version.ifBlank { reusable.version },
                    createdAt = now(),
                    status = TaskStatus.Queued,
                    stage = "Queued",
                    completed = 0,
                    total = 0,
                    error = null,
                    errorDetail = null,
                    errorKind = null,
                    finishedAt = null,
                )
            } else {
                DownloadTask(
                    id = UUID.randomUUID().toString().substring(0, 8),
                    appId = appId,
                    bundleId = bundleId,
                    name = name,
                    icon = icon,
                    version = version,
                    externalVersionId = externalVersionId,
                    stage = "Queued",
                )
            }
            _tasks.update { list -> listOf(task) + list.filterNot { it.id == task.id } }
            persist()
            EnqueueResult.Started(task)
        }
        if (result is EnqueueResult.Started) {
            startService()
            coordinator.dispatch()
        }
        return result
    }

    fun cancel(id: String) {
        coordinator.cancel(id) {
            update(id) { if (it.active) it.copy(status = TaskStatus.Cancelled, stage = "", finishedAt = now()) else it }
        }
        synchronized(lock) { manualDecryptJobs.remove(id) }?.cancel()
    }

    fun retry(id: String) {
        synchronized(lock) {
            update(id) {
                if (it.active) it
                else it.copy(
                    status = TaskStatus.Queued,
                    stage = "Queued",
                    completed = 0,
                    total = 0,
                    error = null,
                    errorDetail = null,
                    errorKind = null,
                    finishedAt = null,
                )
            }
        }
        startService()
        coordinator.dispatch()
    }

    /** Discard existing files (e.g. an IPA missing SINF) and download cleanly from the App Store. */
    fun redownload(id: String) {
        val task = _tasks.value.firstOrNull { it.id == id } ?: return
        if (task.appId <= 0) return
        val runningJob = coordinator.cancel(id) {}
        val manualJob = synchronized(lock) { manualDecryptJobs.remove(id) }?.also { it.cancel() }
        val dir = File(root, task.id)
        val resetAndDispatch = {
            synchronized(lock) {
                update(id) {
                    it.copy(
                        status = TaskStatus.Queued,
                        stage = "Queued",
                        completed = 0,
                        total = 0,
                        ipaPath = null,
                        ipaBytes = 0,
                        decryptedPath = null,
                        encrypted = null,
                        decryptState = DecryptState.Pending,
                        decryptMessage = null,
                        error = null,
                        errorDetail = null,
                        errorKind = null,
                        finishedAt = null,
                    )
                }
            }
            startService()
            coordinator.dispatch()
        }
        if (runningJob != null || manualJob != null) {
            scope.launch(Dispatchers.IO) {
                runCatching { runningJob?.join() }
                runCatching { manualJob?.join() }
                dir.deleteRecursively()
                resetAndDispatch()
            }
        } else {
            scope.launch(Dispatchers.IO) {
                dir.deleteRecursively()
                resetAndDispatch()
            }
        }
    }

    /** Run (or re-run) decryption for a finished download, e.g. after importing an authorization. */
    fun decrypt(id: String) {
        val task = _tasks.value.firstOrNull { it.id == id } ?: return
        if (task.originalFile == null) return
        val job = synchronized(lock) {
            if (manualDecryptJobs[id]?.isActive == true) return
            scope.launch {
                try {
                    startService()
                    decryptTask(id, force = true)
                } finally {
                    synchronized(lock) { manualDecryptJobs.remove(id) }
                }
            }.also { manualDecryptJobs[id] = it }
        }
        job.start()
    }

    /**
     * Add an IPA obtained elsewhere (file manager, PC, other tools): it is copied
     * in, inspected and decrypted like a finished download.
     */
    suspend fun importLocal(uri: android.net.Uri): DownloadTask = withContext(Dispatchers.IO) {
        val resolver = context.contentResolver
        val displayName = resolver.query(uri, arrayOf(android.provider.OpenableColumns.DISPLAY_NAME), null, null, null)
            ?.use { cursor -> if (cursor.moveToFirst()) cursor.getString(0) else null }
            ?: "imported.ipa"
        val safeName = displayName.replace(Regex("[^A-Za-z0-9._\\-]"), "_").let {
            if (it.endsWith(".ipa", ignoreCase = true) || it.endsWith(".tipa", ignoreCase = true)) it else "$it.ipa"
        }
        val id = UUID.randomUUID().toString().substring(0, 8)
        val directory = File(root, id).apply { mkdirs() }
        val file = File(directory, safeName)
        try {
            resolver.openInputStream(uri)?.use { input ->
                file.outputStream().use { input.copyTo(it, 1 shl 20) }
            } ?: error("无法读取所选文件")
            val info = engine.inspectIpa(file)
            val task = DownloadTask(
                id = id,
                appId = 0,
                bundleId = info.bundleId.orEmpty(),
                name = info.name ?: info.bundleDirectory?.removeSuffix(".app") ?: displayName.removeSuffix(".ipa"),
                version = info.shortVersion.orEmpty(),
                status = TaskStatus.Completed,
                ipaPath = file.absolutePath,
                ipaBytes = file.length(),
                encrypted = info.isEncrypted,
                finishedAt = now(),
            )
            _tasks.update { listOf(task) + it }
            persist()
            startService()
            decryptTask(id, force = false)
            _tasks.value.first { it.id == id }
        } catch (error: Exception) {
            directory.deleteRecursively()
            throw error
        }
    }

    fun remove(id: String, deleteFiles: Boolean) {
        val runningJob = coordinator.cancel(id) {}
        val manualJob = synchronized(lock) { manualDecryptJobs.remove(id) }?.also { it.cancel() }
        val task = _tasks.value.firstOrNull { it.id == id }
        _tasks.update { list -> list.filterNot { it.id == id } }
        persist()
        if (deleteFiles && task != null) {
            val dir = File(root, task.id)
            if (runningJob != null || manualJob != null) {
                scope.launch(Dispatchers.IO) {
                    runCatching { runningJob?.join() }
                    runCatching { manualJob?.join() }
                    dir.deleteRecursively()
                }
            } else {
                dir.deleteRecursively()
            }
        }
    }

    // --- parallel task stages -------------------------------------------------

    private suspend fun downloadFromStore(id: String) {
        val task = _tasks.value.firstOrNull { it.id == id } ?: return
        val directory = File(root, task.id).apply { mkdirs() }
        val output = engine.download(
            appId = task.appId,
            bundleId = task.bundleId,
            externalVersionId = task.externalVersionId,
            outputDir = directory,
            acquireLicense = settings.autoLicense.value,
            onEvent = { event -> onEngineEvent(id, event) },
        )
        val file = File(output.output)
        update(id) {
            it.copy(
                ipaPath = file.absolutePath,
                ipaBytes = output.bytes,
                purchased = output.purchased,
                stage = "Inspecting",
            )
        }
    }

    private suspend fun inspectAndDecrypt(id: String) {
        val task = _tasks.value.firstOrNull { it.id == id } ?: return
        val file = task.originalFile ?: return
        val info = runCatching { engine.inspectIpa(file) }.getOrNull()
        update(id) {
            it.copy(
                version = info?.shortVersion ?: it.version,
                encrypted = info?.isEncrypted,
            )
        }
        decryptTask(id, force = false)
        update(id) { it.copy(status = TaskStatus.Completed, stage = "", finishedAt = now()) }
    }

    private fun handleFailure(id: String, error: Throwable) {
        when (error) {
            is EngineException -> update(id) {
                it.copy(
                    status = if (error.cancelled) TaskStatus.Cancelled else TaskStatus.Failed,
                    stage = "",
                    decryptState = if (it.decryptState == DecryptState.Running) DecryptState.Pending else it.decryptState,
                    error = error.display,
                    errorDetail = error.detail,
                    errorKind = error.kind,
                    finishedAt = now(),
                )
            }
            else -> update(id) {
                it.copy(
                    status = TaskStatus.Failed,
                    stage = "",
                    decryptState = if (it.decryptState == DecryptState.Running) DecryptState.Pending else it.decryptState,
                    error = error.message ?: error.toString(),
                    errorDetail = null,
                    errorKind = null,
                    finishedAt = now(),
                )
            }
        }
    }

    private suspend fun decryptTask(id: String, force: Boolean) {
        val task = _tasks.value.firstOrNull { it.id == id } ?: return
        val input = task.originalFile ?: return
        if (task.encrypted == false) {
            update(id) { it.copy(decryptState = DecryptState.NotEncrypted, decryptMessage = null) }
            maybeAutoInstall(input, task.name)
            return
        }
        if (!force && !settings.autoDecrypt.value) {
            update(id) { it.copy(decryptState = DecryptState.Disabled) }
            return
        }
        val authorized = runCatching { engine.authorizationStatus().available }.getOrDefault(false)
        if (!authorized) {
            update(id) {
                it.copy(
                    decryptState = DecryptState.NoAuthorization,
                    decryptMessage = "未导入 FairPlay 授权（.fpauth）或 iPhone 密钥，无法解密。请在「我的 → FairPlay 解密授权」中导入或生成。",
                )
            }
            return
        }
        if (decryptMutex.isLocked) {
            update(id, persist = false) { it.copy(decryptState = DecryptState.Running, stage = "DecryptQueued", completed = 0, total = 0) }
        }
        decryptMutex.withLock {
            val latest = _tasks.value.firstOrNull { it.id == id } ?: return
            val latestInput = latest.originalFile ?: return
            val output = File(latestInput.parentFile, latestInput.name.removeSuffix(".ipa") + ".decrypted.ipa")
            val report = File(latestInput.parentFile, latestInput.name.removeSuffix(".ipa") + ".decrypted.json")
            update(id) { it.copy(decryptState = DecryptState.Running, stage = "Decrypting", completed = 0, total = 0) }
            try {
                val result = engine.decrypt(latestInput, output, report) { event -> onEngineEvent(id, event) }
                update(id) {
                    it.copy(
                        decryptState = DecryptState.Decrypted,
                        decryptedPath = result.output,
                        decryptMessage = "已解密 ${result.encryptedImages} 个镜像 / ${result.decryptedPages} 页" +
                            if (result.plaintextVerified) "，明文哈希校验通过" else "",
                        stage = "",
                    )
                }
                maybeAutoInstall(output, latest.name)
            } catch (cancelled: CancellationException) {
                output.delete()
                update(id) { it.copy(decryptState = DecryptState.Pending, stage = "") }
                throw cancelled
            } catch (error: EngineException) {
                output.delete()
                val formatted = ErrorFormatter.formatDecrypt(context, error)
                update(id) { it.copy(decryptState = DecryptState.Failed, decryptMessage = formatted.summary, stage = "") }
            }
        }
    }

    private fun maybeAutoInstall(file: File, appName: String) {
        if (!settings.autoInstall.value || !IDroid.info(context).installed) return
        val result = runCatching { IDroid.install(context, file, appName) }
        result.onFailure {
            Log.w("DownloadManager", "Failed to auto-install ${file.name}", it)
            notifyAutoInstallFallback(file, appName)
        }
    }

    private fun notifyAutoInstallFallback(file: File, appName: String) {
        val notifications = context.getSystemService(NotificationManager::class.java)
        val channel = "idroid_auto_install"
        if (Build.VERSION.SDK_INT >= 26) {
            notifications.createNotificationChannel(
                NotificationChannel(
                    channel,
                    context.getString(com.ipadownload.R.string.me_auto_install),
                    NotificationManager.IMPORTANCE_HIGH,
                )
            )
        }
        val intent = IDroid.installIntent(context, file, appName)
        val pending = PendingIntent.getActivity(
            context,
            (file.absolutePath.hashCode()),
            intent,
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val notification = NotificationCompat.Builder(context, channel)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle(context.getString(com.ipadownload.R.string.idroid_auto_install_ready_title))
            .setContentText(context.getString(com.ipadownload.R.string.idroid_auto_install_ready_text, file.name))
            .setContentIntent(pending)
            .setAutoCancel(true)
            .setCategory(NotificationCompat.CATEGORY_STATUS)
            .build()
        notifications.notify(4300 + file.absolutePath.hashCode().and(0x7fffffff) % 1000, notification)
    }

    private fun onEngineEvent(id: String, event: EngineEvent) {
        if (event is EngineEvent.Progress) {
            update(id, persist = false) {
                it.copy(stage = event.stage, completed = event.completed, total = event.total ?: 0)
            }
        }
    }

    // --- persistence & service --------------------------------------------------

    private fun update(id: String, persist: Boolean = true, transform: (DownloadTask) -> DownloadTask) {
        _tasks.update { list -> list.map { if (it.id == id) transform(it) else it } }
        if (persist) persist()
    }

    private fun load(): List<DownloadTask> = runCatching {
        json.decodeFromString(ListSerializer(DownloadTask.serializer()), storeFile.readText())
    }.getOrDefault(emptyList())

    @Synchronized
    private fun persist() {
        runCatching {
            val temporary = File(storeFile.parentFile, storeFile.name + ".tmp")
            temporary.writeText(json.encodeToString(ListSerializer(DownloadTask.serializer()), _tasks.value))
            temporary.renameTo(storeFile)
        }
    }

    private fun startService() = DownloadService.start(context)

    private fun now() = System.currentTimeMillis()
}
