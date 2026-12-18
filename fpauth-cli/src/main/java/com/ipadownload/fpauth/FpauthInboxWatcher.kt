package com.ipadownload.fpauth

import android.os.Build
import android.os.FileObserver
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.io.File
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Watches the ADB shared directory (`/sdcard/Android/data/<pkg>/files/fpauth/`) for any incoming
 * `.fpauth` file (e.g. pushed via `adb push`) and triggers automatic import once the file finishes writing.
 *
 * Uses both [FileObserver] and a lightweight periodic scan because Android FUSE/scoped external
 * storage does not always dispatch inotify events for files written from the `adb` shell process.
 */
class FpauthInboxWatcher(
    private val directory: File,
    private val scope: CoroutineScope,
    private val onDetected: suspend (File) -> Unit,
) {
    private var observer: FileObserver? = null
    private var pollJob: Job? = null
    private val handling = AtomicBoolean(false)
    private val seenSignatures = mutableSetOf<String>()

    fun start() {
        if (!directory.exists()) directory.mkdirs()
        startObserver()
        pollJob?.cancel()
        pollJob = scope.launch(Dispatchers.IO) {
            while (isActive) {
                scanNow()
                delay(1200)
            }
        }
    }

    fun stop() {
        observer?.stopWatching()
        observer = null
        pollJob?.cancel()
        pollJob = null
    }

    /** Clears previous failure deduplication and scans immediately. */
    fun triggerManualScan() {
        seenSignatures.clear()
        scope.launch(Dispatchers.IO) { scanNow() }
    }

    private fun startObserver() {
        observer?.stopWatching()
        val mask = FileObserver.CLOSE_WRITE or FileObserver.MOVED_TO or FileObserver.CREATE
        val obs = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            object : FileObserver(directory, mask) {
                override fun onEvent(event: Int, path: String?) {
                    if (path != null && path.endsWith(".fpauth", ignoreCase = true)) {
                        scope.launch(Dispatchers.IO) { scanNow() }
                    }
                }
            }
        } else {
            @Suppress("DEPRECATION")
            object : FileObserver(directory.absolutePath, mask) {
                override fun onEvent(event: Int, path: String?) {
                    if (path != null && path.endsWith(".fpauth", ignoreCase = true)) {
                        scope.launch(Dispatchers.IO) { scanNow() }
                    }
                }
            }
        }
        observer = obs
        runCatching { obs.startWatching() }
    }

    private suspend fun scanNow() {
        if (!handling.compareAndSet(false, true)) return
        try {
            val candidates = directory.listFiles()
                ?.filter { it.isFile && it.name.endsWith(".fpauth", ignoreCase = true) }
                ?.sortedByDescending { it.lastModified() }
                .orEmpty()
            for (file in candidates) {
                if (!waitUntilStable(file)) continue
                val sig = "${file.name}:${file.length()}:${file.lastModified()}"
                if (sig in seenSignatures) continue
                if (!FpauthCliBundle.hasFpauthHeader(file)) continue
                seenSignatures.add(sig)
                onDetected(file)
                break
            }
        } finally {
            handling.set(false)
        }
    }

    private suspend fun waitUntilStable(file: File): Boolean {
        val firstSize = file.length()
        val firstMtime = file.lastModified()
        if (firstSize < 19L) return false
        delay(250)
        if (!file.isFile) return false
        return file.length() == firstSize && file.lastModified() == firstMtime
    }
}
