package com.ipadownload.download

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class DownloadMatcherTest {
    private fun task(
        id: String = "t1",
        appId: Long = 100L,
        bundleId: String = "com.example.app",
        version: String = "1.2.0",
        externalVersionId: String = "",
        status: TaskStatus = TaskStatus.Completed,
        stage: String = "",
        completed: Long = 0,
        total: Long = 0,
        decryptState: DecryptState = DecryptState.Decrypted,
    ) = DownloadTask(
        id = id,
        appId = appId,
        bundleId = bundleId,
        name = "Example",
        version = version,
        externalVersionId = externalVersionId,
        status = status,
        stage = stage,
        completed = completed,
        total = total,
        decryptState = decryptState,
    )

    @Test
    fun detectsAlreadyDownloadedSameVersionAndAllowsNewerVersion() {
        val tasks = listOf(task(version = "1.2.0", status = TaskStatus.Completed))

        val same = DownloadMatcher.stateFor(tasks, 100L, "com.example.app", "1.2.0", hasLocalFile = { true })
        assertTrue(same is AppDownloadState.Downloaded)

        val newer = DownloadMatcher.stateFor(tasks, 100L, "com.example.app", "1.3.0", hasLocalFile = { true })
        assertEquals(AppDownloadState.Idle, newer)

        val deletedFile = DownloadMatcher.stateFor(tasks, 100L, "com.example.app", "1.2.0", hasLocalFile = { false })
        assertEquals(AppDownloadState.Idle, deletedFile)
    }

    @Test
    fun prioritizesActiveDownloadProgressOverOlderCompletedTask() {
        val running = task(
            id = "t2",
            version = "2.0.0",
            status = TaskStatus.Running,
            stage = "Downloading",
            completed = 45,
            total = 100,
            decryptState = DecryptState.Pending,
        )
        val state = DownloadMatcher.stateFor(listOf(running), 100L, "com.example.app", "2.0.0")
        assertTrue(state is AppDownloadState.Downloading)
        state as AppDownloadState.Downloading
        assertEquals(45, state.percent)
        assertEquals(false, state.decrypting)
    }

    @Test
    fun reportsQueuedAndDecryptingStates() {
        val queued = task(id = "q", version = "1.0", status = TaskStatus.Queued, decryptState = DecryptState.Pending)
        assertTrue(DownloadMatcher.stateFor(listOf(queued), 100L, "com.example.app", "1.0") is AppDownloadState.Queued)

        val decrypting = task(
            id = "d",
            version = "1.0",
            status = TaskStatus.Completed,
            stage = "Decrypting",
            decryptState = DecryptState.Running,
        )
        val decState = DownloadMatcher.stateFor(listOf(decrypting), 100L, "com.example.app", "1.0")
        assertTrue(decState is AppDownloadState.Downloading && decState.decrypting)

        val decryptQueued = task(
            id = "dq",
            version = "1.0",
            status = TaskStatus.Running,
            stage = "DecryptQueued",
            decryptState = DecryptState.Running,
        )
        val dqState = DownloadMatcher.stateFor(listOf(decryptQueued), 100L, "com.example.app", "1.0")
        assertTrue(dqState is AppDownloadState.Downloading && dqState.decrypting)
    }

    @Test
    fun distinguishesExternalVersionIdsAndMatchesImportedByBundleId() {
        val v1 = task(id = "v1", version = "1.0", externalVersionId = "8001", status = TaskStatus.Completed)
        val imported = task(id = "imp", appId = 0, bundleId = "com.example.local", version = "3.1", status = TaskStatus.Completed)

        assertTrue(DownloadMatcher.stateFor(listOf(v1), 100L, "com.example.app", "1.0", "8001", hasLocalFile = { true }) is AppDownloadState.Downloaded)
        assertEquals(AppDownloadState.Idle, DownloadMatcher.stateFor(listOf(v1), 100L, "com.example.app", "1.1", "8002", hasLocalFile = { true }))
        assertTrue(DownloadMatcher.stateFor(listOf(imported), 999L, "com.example.local", "3.1", hasLocalFile = { true }) is AppDownloadState.Downloaded)
    }

    @Test
    fun findsReusableFailedOrCancelledTaskForSameVersion() {
        val failed = task(id = "f1", version = "1.2.0", status = TaskStatus.Failed)
        assertEquals("f1", DownloadMatcher.findReusableInactive(listOf(failed), 100L, "com.example.app", "1.2.0")?.id)
        assertNull(DownloadMatcher.findReusableInactive(listOf(failed), 100L, "com.example.app", "1.3.0"))
    }

    @Test
    fun matchesActiveLatestDownloadEvenWhenCdnVersionDiffers() {
        val running = task(
            id = "r1",
            version = "20.1",
            status = TaskStatus.Running,
            stage = "Downloading",
            completed = 30,
            total = 100,
            decryptState = DecryptState.Pending,
        )
        val state = DownloadMatcher.stateFor(listOf(running), 100L, "com.example.app", "20.0")
        assertTrue(state is AppDownloadState.Downloading)
        assertEquals(30, (state as AppDownloadState.Downloading).percent)
    }

    @Test
    fun treatsTrailingZeroVersionsFromInfoPlistAsSameVersion() {
        val completed = task(id = "c1", version = "20.1.0", status = TaskStatus.Completed)
        assertTrue(DownloadMatcher.stateFor(listOf(completed), 100L, "com.example.app", "20.1", hasLocalFile = { true }) is AppDownloadState.Downloaded)
        assertEquals(AppDownloadState.Idle, DownloadMatcher.stateFor(listOf(completed), 100L, "com.example.app", "20.1.1", hasLocalFile = { true }))
        assertEquals(AppDownloadState.Idle, DownloadMatcher.stateFor(listOf(completed), 100L, "com.example.app", "20.2", hasLocalFile = { true }))

        assertTrue(DownloadMatcher.versionsEqual("1.0", "1.0.0"))
        assertTrue(DownloadMatcher.versionsEqual("v20.1", "20.1.0"))
    }

    @Test
    fun preventsDuplicateLatestDownloadWhenLookupCdnReportsStaleOlderVersion() {
        val completed = task(id = "c1", version = "20.1.0", status = TaskStatus.Completed)

        // Stale iTunes Lookup CDN reports 20.0 while 20.1.0 is already downloaded
        val staleLatest = DownloadMatcher.stateFor(listOf(completed), 100L, "com.example.app", "20.0", hasLocalFile = { true })
        assertTrue(staleLatest is AppDownloadState.Downloaded)

        // Explicit historical version download in Versions screen is still allowed
        val explicitOlder = DownloadMatcher.stateFor(listOf(completed), 100L, "com.example.app", "20.0", "8600001", hasLocalFile = { true })
        assertEquals(AppDownloadState.Idle, explicitOlder)

        // Genuine newer version update is still allowed
        val newerUpdate = DownloadMatcher.stateFor(listOf(completed), 100L, "com.example.app", "20.10.0", hasLocalFile = { true })
        assertEquals(AppDownloadState.Idle, newerUpdate)

        assertTrue((DownloadMatcher.compareNumericVersions("20.10.0", "20.2.0") ?: 0) > 0)
        assertTrue((DownloadMatcher.compareNumericVersions("1.261211.19", "1.261211.9") ?: 0) > 0)
    }
}
