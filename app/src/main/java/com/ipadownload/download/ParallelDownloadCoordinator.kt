package com.ipadownload.download

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * Coordinates bounded parallel network downloads with pipelined post-download processing
 * (inspection + decryption).
 *
 * Up to [maxConcurrentDownloads] tasks hold network download slots simultaneously. As soon as
 * a task finishes its download phase, it releases its download slot so the next queued task can
 * begin transferring immediately while the completed task runs post-download work.
 */
internal class ParallelDownloadCoordinator(
    private val scope: CoroutineScope,
    private val lock: Any,
    private val maxConcurrentDownloads: () -> Int,
    private val pickNextQueued: (activeIds: Set<String>) -> String?,
    private val onStart: (id: String) -> Unit,
    private val runDownload: suspend (id: String) -> Unit,
    private val runPostDownload: suspend (id: String) -> Unit,
    private val onCancelled: suspend (id: String) -> Unit,
    private val onError: suspend (id: String, error: Throwable) -> Unit,
) {
    private val activeJobs = mutableMapOf<String, Job>()
    private val downloadSlotIds = mutableSetOf<String>()

    fun dispatch() {
        val toStart = mutableListOf<Job>()
        synchronized(lock) {
            val limit = maxConcurrentDownloads().coerceAtLeast(1)
            while (downloadSlotIds.size < limit) {
                val nextId = pickNextQueued(activeJobs.keys) ?: break
                downloadSlotIds += nextId
                onStart(nextId)
                val job = scope.launch(start = CoroutineStart.LAZY) { execute(nextId) }
                activeJobs[nextId] = job
                toStart += job
            }
        }
        toStart.forEach { it.start() }
    }

    /**
     * Cancels [id] if it is currently executing; otherwise runs [onNotRunning] atomically under
     * the scheduler lock so a queued task cannot race with [dispatch].
     */
    fun cancel(id: String, onNotRunning: () -> Unit): Job? {
        val running = synchronized(lock) {
            val job = activeJobs[id]
            if (job == null) {
                onNotRunning()
            }
            job
        }
        running?.cancel()
        return running
    }

    fun activeDownloadCount(): Int = synchronized(lock) { downloadSlotIds.size }

    fun activeJobCount(): Int = synchronized(lock) { activeJobs.size }

    private fun releaseDownloadSlot(id: String) {
        val released = synchronized(lock) { downloadSlotIds.remove(id) }
        if (released) dispatch()
    }

    private suspend fun execute(id: String) {
        try {
            var downloadSucceeded = false
            try {
                runDownload(id)
                downloadSucceeded = true
            } finally {
                releaseDownloadSlot(id)
            }
            if (downloadSucceeded) {
                runPostDownload(id)
            }
        } catch (cancelled: CancellationException) {
            withContext(NonCancellable) { onCancelled(id) }
            throw cancelled
        } catch (error: Throwable) {
            onError(id, error)
        } finally {
            synchronized(lock) {
                activeJobs.remove(id)
                downloadSlotIds.remove(id)
            }
            dispatch()
        }
    }
}
