package com.ipadownload.download

/** Live download status for a specific app + version, shown on download buttons across screens. */
sealed interface AppDownloadState {
    data object Idle : AppDownloadState
    data class Queued(val task: DownloadTask) : AppDownloadState
    data class Downloading(
        val task: DownloadTask,
        val percent: Int?,
        val decrypting: Boolean,
    ) : AppDownloadState
    data class Downloaded(val task: DownloadTask) : AppDownloadState
}

/**
 * Shared matching rules for deduplicating same-app/same-version downloads and deriving live button
 * state consistently between [DownloadManager] and all UI surfaces.
 */
object DownloadMatcher {
    fun matchesApp(task: DownloadTask, appId: Long, bundleId: String): Boolean {
        if (appId > 0 && task.appId > 0) return task.appId == appId
        val reqBundle = bundleId.trim()
        val taskBundle = task.bundleId.trim()
        return reqBundle.isNotEmpty() && taskBundle.isNotEmpty() && taskBundle.equals(reqBundle, ignoreCase = true)
    }

    fun normalizeVersion(raw: String): String {
        val trimmed = raw.trim().removePrefix("v").removePrefix("V")
        if (trimmed.isEmpty()) return ""
        val parts = trimmed.split('.')
        if (parts.all { part -> part.isNotEmpty() && part.all(Char::isDigit) }) {
            val normalized = parts.map { it.trimStart('0').ifEmpty { "0" } }.toMutableList()
            while (normalized.size > 1 && normalized.last() == "0") {
                normalized.removeAt(normalized.lastIndex)
            }
            return normalized.joinToString(".")
        }
        return trimmed.lowercase()
    }

    fun versionsEqual(a: String, b: String): Boolean {
        val na = normalizeVersion(a)
        val nb = normalizeVersion(b)
        return na.isNotEmpty() && nb.isNotEmpty() && na == nb
    }

    /**
     * Compares two dot-separated numeric version strings (ignoring trailing `.0` segments).
     * Returns `< 0` if `a < b`, `0` if equal, `> 0` if `a > b`, or `null` if either string is
     * blank or contains non-numeric components.
     */
    fun compareNumericVersions(a: String, b: String): Int? {
        val pa = parseNumericParts(a) ?: return null
        val pb = parseNumericParts(b) ?: return null
        val count = maxOf(pa.size, pb.size)
        for (i in 0 until count) {
            val segA = pa.getOrElse(i) { "0" }
            val segB = pb.getOrElse(i) { "0" }
            if (segA.length != segB.length) return segA.length.compareTo(segB.length)
            val cmp = segA.compareTo(segB)
            if (cmp != 0) return cmp
        }
        return 0
    }

    private fun parseNumericParts(raw: String): List<String>? {
        val trimmed = raw.trim().removePrefix("v").removePrefix("V")
        if (trimmed.isEmpty()) return null
        val parts = trimmed.split('.')
        if (!parts.all { part -> part.isNotEmpty() && part.all(Char::isDigit) }) return null
        return parts.map { it.trimStart('0').ifEmpty { "0" } }
    }

    fun matchesVersion(task: DownloadTask, version: String, externalVersionId: String = ""): Boolean {
        val reqExt = externalVersionId.trim()
        val taskExt = task.externalVersionId.trim()
        val reqVer = version.trim()
        val taskVer = task.version.trim()

        if (reqExt.isNotEmpty()) {
            if (taskExt.isNotEmpty()) return taskExt == reqExt
            return versionsEqual(taskVer, reqVer)
        }
        if (reqVer.isNotEmpty() && taskVer.isNotEmpty()) {
            return versionsEqual(taskVer, reqVer)
        }
        return taskExt.isEmpty()
    }

    /**
     * Checks whether a completed task already satisfies the requested download.
     * For explicit historical version requests (`externalVersionId` non-empty), requires an exact
     * version match. For "Download latest" requests (`externalVersionId` empty), also treats an
     * already-downloaded newer version (`task.version >= requestedVersion`) as satisfied so a stale
     * iTunes Lookup CDN edge reporting an older version cannot trigger a redundant re-download.
     */
    fun satisfiesCompletedVersion(task: DownloadTask, version: String, externalVersionId: String = ""): Boolean {
        if (matchesVersion(task, version, externalVersionId)) return true
        if (externalVersionId.trim().isNotEmpty()) return false
        val cmp = compareNumericVersions(task.version, version) ?: return false
        return cmp >= 0
    }

    fun stateFor(
        tasks: List<DownloadTask>,
        appId: Long,
        bundleId: String,
        version: String,
        externalVersionId: String = "",
        hasLocalFile: (DownloadTask) -> Boolean = { it.installableFile != null || it.originalFile != null },
    ): AppDownloadState {
        val reqExt = externalVersionId.trim()
        val sameApp = tasks.filter { matchesApp(it, appId, bundleId) }
        if (sameApp.isEmpty()) return AppDownloadState.Idle

        val active = sameApp.firstOrNull { task ->
            val isActive = task.active || (task.status == TaskStatus.Completed && task.decryptState == DecryptState.Running)
            if (!isActive) return@firstOrNull false
            // Never start a second concurrent "latest" download for the same app even if
            // Apple's chart and lookup CDN edges momentarily report slightly different versions.
            val bothLatest = reqExt.isEmpty() && task.externalVersionId.trim().isEmpty()
            bothLatest || matchesVersion(task, version, externalVersionId)
        }
        if (active != null) {
            if (active.status == TaskStatus.Queued) return AppDownloadState.Queued(active)
            val decrypting = active.decryptState == DecryptState.Running ||
                active.stage == "Decrypting" ||
                active.stage == "DecryptQueued"
            val percent = if (!decrypting && active.stage == "Downloading" && active.total > 0) {
                ((active.progress ?: 0f) * 100f).toInt().coerceIn(0, 100)
            } else {
                null
            }
            return AppDownloadState.Downloading(active, percent, decrypting)
        }

        val completed = sameApp.firstOrNull {
            it.status == TaskStatus.Completed && satisfiesCompletedVersion(it, version, externalVersionId) && hasLocalFile(it)
        }
        if (completed != null) return AppDownloadState.Downloaded(completed)

        return AppDownloadState.Idle
    }

    fun findReusableInactive(
        tasks: List<DownloadTask>,
        appId: Long,
        bundleId: String,
        version: String,
        externalVersionId: String = "",
    ): DownloadTask? = tasks.firstOrNull {
        (it.status == TaskStatus.Failed || it.status == TaskStatus.Cancelled) &&
            matchesApp(it, appId, bundleId) &&
            matchesVersion(it, version, externalVersionId)
    }
}
