package com.ipadownload.download

import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.Collections
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicInteger

class ParallelDownloadCoordinatorTest {

    @Test
    fun runsUpToLimitInParallelAndPipelinesSlotReleaseBeforePostDownloadFinishes() = runBlocking {
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
        try {
            val lock = Any()
            val queue = ArrayDeque(listOf("t1", "t2", "t3", "t4", "t5"))
            val started = Collections.synchronizedList(mutableListOf<String>())
            val downloadEntered = ConcurrentHashMap<String, CompletableDeferred<Unit>>()
            val downloadRelease = ConcurrentHashMap<String, CompletableDeferred<Unit>>()
            val postEntered = ConcurrentHashMap<String, CompletableDeferred<Unit>>()
            val postRelease = ConcurrentHashMap<String, CompletableDeferred<Unit>>()
            val completed = ConcurrentHashMap<String, CompletableDeferred<Unit>>()
            listOf("t1", "t2", "t3", "t4", "t5").forEach { id ->
                downloadEntered[id] = CompletableDeferred()
                downloadRelease[id] = CompletableDeferred()
                postEntered[id] = CompletableDeferred()
                postRelease[id] = CompletableDeferred()
                completed[id] = CompletableDeferred()
            }

            val inFlightDownloads = AtomicInteger(0)
            val peakDownloads = AtomicInteger(0)

            val coordinator = ParallelDownloadCoordinator(
                scope = scope,
                lock = lock,
                maxConcurrentDownloads = { 3 },
                pickNextQueued = { active -> queue.firstOrNull { it !in active } },
                onStart = { id ->
                    queue.remove(id)
                    started += id
                },
                runDownload = { id ->
                    val now = inFlightDownloads.incrementAndGet()
                    peakDownloads.accumulateAndGet(now, ::maxOf)
                    downloadEntered[id]!!.complete(Unit)
                    try {
                        downloadRelease[id]!!.await()
                    } finally {
                        inFlightDownloads.decrementAndGet()
                    }
                },
                runPostDownload = { id ->
                    postEntered[id]!!.complete(Unit)
                    postRelease[id]!!.await()
                    completed[id]!!.complete(Unit)
                },
                onCancelled = {},
                onError = { _, err -> throw err },
            )

            coordinator.dispatch()

            // First 3 tasks must enter download concurrently while t4 and t5 stay queued.
            withTimeout(3000) {
                downloadEntered["t1"]!!.await()
                downloadEntered["t2"]!!.await()
                downloadEntered["t3"]!!.await()
            }
            assertEquals(3, peakDownloads.get())
            assertEquals(listOf("t1", "t2", "t3"), started.toList())
            assertEquals(false, downloadEntered["t4"]!!.isCompleted)

            // Finish t1's network download while keeping t1 blocked inside post-download (decryption).
            // t4 must start downloading immediately without waiting for t1's decryption!
            downloadRelease["t1"]!!.complete(Unit)
            withTimeout(3000) {
                postEntered["t1"]!!.await()
                downloadEntered["t4"]!!.await()
            }
            assertEquals(false, completed["t1"]!!.isCompleted)
            assertEquals(false, downloadEntered["t5"]!!.isCompleted)

            // Finish remaining downloads and post-download steps.
            listOf("t2", "t3", "t4", "t5").forEach { downloadRelease[it]!!.complete(Unit) }
            listOf("t1", "t2", "t3", "t4", "t5").forEach { postRelease[it]!!.complete(Unit) }
            withTimeout(3000) {
                listOf("t1", "t2", "t3", "t4", "t5").forEach { completed[it]!!.await() }
            }
            assertEquals(3, peakDownloads.get())
            assertEquals(listOf("t1", "t2", "t3", "t4", "t5"), started.toList())
        } finally {
            scope.cancel()
        }
    }

    @Test
    fun cancellingOneRunningTaskLeavesPeersRunningAndPromotesNextQueued() = runBlocking {
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
        try {
            val lock = Any()
            val queue = ArrayDeque(listOf("t1", "t2", "t3"))
            val entered = mapOf(
                "t1" to CompletableDeferred<Unit>(),
                "t2" to CompletableDeferred<Unit>(),
                "t3" to CompletableDeferred<Unit>(),
            )
            val release = mapOf(
                "t1" to CompletableDeferred<Unit>(),
                "t2" to CompletableDeferred<Unit>(),
                "t3" to CompletableDeferred<Unit>(),
            )
            val cancelled = CompletableDeferred<String>()
            val finished = Collections.synchronizedSet(mutableSetOf<String>())
            val done1 = CompletableDeferred<Unit>()
            val done3 = CompletableDeferred<Unit>()

            val coordinator = ParallelDownloadCoordinator(
                scope = scope,
                lock = lock,
                maxConcurrentDownloads = { 2 },
                pickNextQueued = { active -> queue.firstOrNull { it !in active } },
                onStart = { id -> queue.remove(id) },
                runDownload = { id ->
                    entered[id]!!.complete(Unit)
                    release[id]!!.await()
                },
                runPostDownload = { id ->
                    finished += id
                    if (id == "t1") done1.complete(Unit)
                    if (id == "t3") done3.complete(Unit)
                },
                onCancelled = { id -> cancelled.complete(id) },
                onError = { _, err -> throw err },
            )

            coordinator.dispatch()
            withTimeout(3000) {
                entered["t1"]!!.await()
                entered["t2"]!!.await()
            }

            // Cancel t2 only; t1 keeps running and t3 is promoted immediately.
            coordinator.cancel("t2") { error("t2 should be running") }
            withTimeout(3000) {
                assertEquals("t2", cancelled.await())
                entered["t3"]!!.await()
            }

            release["t1"]!!.complete(Unit)
            release["t3"]!!.complete(Unit)
            withTimeout(3000) {
                done1.await()
                done3.await()
            }
            assertEquals(setOf("t1", "t3"), finished)
        } finally {
            scope.cancel()
        }
    }

    @Test
    fun increasingConcurrencyLimitAtRuntimeStartsQueuedTasksImmediately() = runBlocking {
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
        try {
            val lock = Any()
            val limit = AtomicInteger(1)
            val queue = ArrayDeque(listOf("t1", "t2", "t3"))
            val entered = mapOf(
                "t1" to CompletableDeferred<Unit>(),
                "t2" to CompletableDeferred<Unit>(),
                "t3" to CompletableDeferred<Unit>(),
            )
            val release = CompletableDeferred<Unit>()
            val allDone = AtomicInteger(0)
            val finishedAll = CompletableDeferred<Unit>()

            val coordinator = ParallelDownloadCoordinator(
                scope = scope,
                lock = lock,
                maxConcurrentDownloads = { limit.get() },
                pickNextQueued = { active -> queue.firstOrNull { it !in active } },
                onStart = { id -> queue.remove(id) },
                runDownload = { id ->
                    entered[id]!!.complete(Unit)
                    release.await()
                },
                runPostDownload = {
                    if (allDone.incrementAndGet() == 3) finishedAll.complete(Unit)
                },
                onCancelled = {},
                onError = { _, err -> throw err },
            )

            coordinator.dispatch()
            withTimeout(3000) { entered["t1"]!!.await() }
            assertEquals(false, entered["t2"]!!.isCompleted)

            // Raising limit to 3 and dispatching immediately starts t2 and t3 alongside t1.
            limit.set(3)
            coordinator.dispatch()
            withTimeout(3000) {
                entered["t2"]!!.await()
                entered["t3"]!!.await()
            }

            release.complete(Unit)
            withTimeout(3000) { finishedAll.await() }
            assertEquals(3, allDone.get())
        } finally {
            scope.cancel()
        }
    }

    @Test
    fun failureInOneTaskDoesNotAbortPeersAndAllowsQueuedTaskToProceed() = runBlocking {
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
        try {
            val lock = Any()
            val queue = ArrayDeque(listOf("fail1", "ok2", "ok3"))
            val ok2Entered = CompletableDeferred<Unit>()
            val ok2Release = CompletableDeferred<Unit>()
            val failedId = CompletableDeferred<String>()
            val ok2Done = CompletableDeferred<Unit>()
            val ok3Done = CompletableDeferred<Unit>()

            val coordinator = ParallelDownloadCoordinator(
                scope = scope,
                lock = lock,
                maxConcurrentDownloads = { 2 },
                pickNextQueued = { active -> queue.firstOrNull { it !in active } },
                onStart = { id -> queue.remove(id) },
                runDownload = { id ->
                    if (id == "fail1") throw IllegalStateException("network reset")
                    if (id == "ok2") {
                        ok2Entered.complete(Unit)
                        ok2Release.await()
                    }
                },
                runPostDownload = { id ->
                    if (id == "ok2") ok2Done.complete(Unit)
                    if (id == "ok3") ok3Done.complete(Unit)
                },
                onCancelled = {},
                onError = { id, _ -> failedId.complete(id) },
            )

            coordinator.dispatch()
            withTimeout(3000) {
                assertEquals("fail1", failedId.await())
                ok2Entered.await()
                ok3Done.await()
            }
            ok2Release.complete(Unit)
            withTimeout(3000) { ok2Done.await() }
            assertTrue(ok2Done.isCompleted && ok3Done.isCompleted)
        } finally {
            scope.cancel()
        }
    }
}
