package com.ipadownload.download

import kotlinx.serialization.Serializable
import java.io.File

@Serializable
enum class TaskStatus { Queued, Running, Completed, Failed, Cancelled }

@Serializable
enum class DecryptState {
    /** Not attempted yet. */
    Pending,
    Running,
    Decrypted,
    /** The main executable has cryptid 0: installable as is. */
    NotEncrypted,
    /** No FairPlay authorization (.fpauth) has been imported. */
    NoAuthorization,
    /** Automatic decryption is switched off. */
    Disabled,
    Failed,
}

@Serializable
data class DownloadTask(
    val id: String,
    val appId: Long,
    val bundleId: String,
    val name: String,
    val icon: String? = null,
    /** Display version, e.g. "8.0.81" (may be filled in after download). */
    val version: String = "",
    /** Apple external version ID; empty means the latest version. */
    val externalVersionId: String = "",
    val createdAt: Long = System.currentTimeMillis(),
    val status: TaskStatus = TaskStatus.Queued,
    val stage: String = "",
    val completed: Long = 0,
    val total: Long = 0,
    val ipaPath: String? = null,
    val ipaBytes: Long = 0,
    val encrypted: Boolean? = null,
    val decryptState: DecryptState = DecryptState.Pending,
    val decryptedPath: String? = null,
    val decryptMessage: String? = null,
    val purchased: Boolean = false,
    val error: String? = null,
    val errorDetail: String? = null,
    val errorKind: String? = null,
    val finishedAt: Long? = null,
) {
    val active: Boolean get() = status == TaskStatus.Queued || status == TaskStatus.Running
    val progress: Float? get() = if (total > 0) (completed.toFloat() / total).coerceIn(0f, 1f) else null

    /** The IPA that iDroid can run: the decrypted copy, or the original when it is not encrypted. */
    val installableFile: File?
        get() = decryptedPath?.let(::File)?.takeIf { it.isFile }
            ?: ipaPath?.let(::File)?.takeIf { it.isFile && encrypted == false }

    val originalFile: File? get() = ipaPath?.let(::File)?.takeIf { it.isFile }
}

/** String-resource id for a native engine operation stage, or 0 for an unknown stage. */
@androidx.annotation.StringRes
fun stageLabelRes(stage: String): Int = when (stage) {
    "Preparing" -> com.ipadownload.R.string.stage_preparing
    "Authenticating" -> com.ipadownload.R.string.stage_authenticating
    "Metadata" -> com.ipadownload.R.string.stage_metadata
    "Licensing" -> com.ipadownload.R.string.stage_licensing
    "Downloading" -> com.ipadownload.R.string.stage_downloading
    "Processing" -> com.ipadownload.R.string.stage_processing
    "Verifying" -> com.ipadownload.R.string.stage_verifying
    "Publishing" -> com.ipadownload.R.string.stage_publishing
    "DecryptQueued" -> com.ipadownload.R.string.stage_decrypt_queued
    "Decrypting" -> com.ipadownload.R.string.stage_decrypting
    "Inspecting" -> com.ipadownload.R.string.stage_inspecting
    "Queued" -> com.ipadownload.R.string.stage_queued
    else -> 0
}
