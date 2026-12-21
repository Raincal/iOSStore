package com.ipadownload.core

import android.content.Context
import android.net.Uri
import com.ipadownload.AppGraph
import com.ipadownload.R
import com.ipadownload.download.DecryptState
import com.ipadownload.download.TaskStatus
import com.ipadownload.fpauth.FpauthCliBundle
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File

/**
 * Shared importer for `.fpauth` FairPlay authorization files, and 16-byte iPhone keys
 * (ipadecrypt's `credentials/<id>.bin`), arriving from any channel
 * (ADB auto-watcher, LAN HTTP upload, document picker, or incoming Android Share/View intent).
 */
object FairPlayImporter {
    /**
     * Validates and imports [source] into the native engine, refreshes session state,
     * optionally deletes [source] (for ADB inbox hygiene), and triggers decryption on any
     * completed downloads that were waiting for authorization.
     */
    suspend fun importFromFile(
        context: Context,
        graph: AppGraph,
        source: File,
        deleteSourceOnSuccess: Boolean = false,
    ): Long {
        val iphoneKey = source.length() == IPHONE_KEY_BYTES
        if (!iphoneKey && !FpauthCliBundle.hasFpauthHeader(source)) {
            throw IllegalArgumentException(context.getString(R.string.fp_invalid_auth_file))
        }
        val size = source.length()
        graph.engine.importAuthorization(source, replace = true)
        if (deleteSourceOnSuccess) {
            runCatching { source.delete() }
        }
        graph.session.refreshAuthorization()
        decryptWaitingTasks(graph)
        return if (iphoneKey) size else graph.session.authorization.value.bytes ?: size
    }

    /** The size of an iPhone key: ipadecrypt's per-account credential. */
    const val IPHONE_KEY_BYTES = 16L

    suspend fun importFromUri(context: Context, graph: AppGraph, uri: Uri): Long {
        val staged = File(context.cacheDir, "import-${System.nanoTime()}.fpauth")
        try {
            withContext(Dispatchers.IO) {
                context.contentResolver.openInputStream(uri)?.use { input ->
                    staged.outputStream().use { output -> input.copyTo(output) }
                } ?: error(context.getString(R.string.fp_read_failed))
            }
            return importFromFile(context, graph, staged, deleteSourceOnSuccess = false)
        } finally {
            runCatching { staged.delete() }
        }
    }

    private fun decryptWaitingTasks(graph: AppGraph) {
        graph.downloads.tasks.value
            .filter { it.status == TaskStatus.Completed && it.decryptState == DecryptState.NoAuthorization }
            .forEach { graph.downloads.decrypt(it.id) }
    }
}
