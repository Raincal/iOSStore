package com.ipadownload.core

import kotlinx.serialization.SerialName
import kotlinx.serialization.Serializable

/** A failure reported by the native engine (engine `Failure` summary + local diagnostic). */
class EngineException(
    val kind: String,
    val title: String,
    override val message: String,
    val action: String = "",
    val detail: String = "",
) : Exception(message) {
    val needsVerificationCode get() = kind == "VerificationRequired"
    val needsSignIn get() = kind in setOf("AuthenticationRequired", "AuthenticationRejected", "UnlockRequired")
    val cancelled get() = kind == "Cancelled"

    /** A user-facing one-paragraph description. */
    val display: String
        get() = buildString {
            append(title.ifBlank { kind })
            if (message.isNotBlank() && message != title) append("：").append(message)
        }
}

sealed interface EngineEvent {
    data class Progress(val stage: String, val label: String, val completed: Long, val total: Long?) : EngineEvent
    data class Step(val id: String, val state: String, val detail: String) : EngineEvent
    data class Transfer(val id: String, val bytes: Long) : EngineEvent
}

@Serializable
data class Account(
    val email: String = "",
    val name: String = "",
    val directoryServicesId: String = "",
    val storeFront: String = "",
    val country: String? = null,
    val pod: String = "",
)

@Serializable
data class Check(
    val ok: Boolean = false,
    val version: String? = null,
    val id: String? = null,
    val error: String? = null,
)

@Serializable
data class AssetsCheck(val ok: Boolean = false, val directory: String? = null, val bytes: Long = 0)

@Serializable
data class EnvironmentStatus(
    val unicorn: Check = Check(),
    val hardware: Check = Check(),
    val assets: AssetsCheck = AssetsCheck(),
    val authorization: Check = Check(),
)

@Serializable
data class OwnedApp(
    val id: Long = 0,
    @SerialName("bundleID") val bundleId: String = "",
    val name: String = "",
    val version: String = "",
    val price: Double = 0.0,
    val purchaseDate: String? = null,
)

@Serializable
data class PurchasesPage(
    val count: Int = 0,
    val totalCount: Int = 0,
    val page: Int = 1,
    val apps: List<OwnedApp> = emptyList(),
)

@Serializable
data class VersionList(
    @SerialName("externalVersionIdentifiers") val ids: List<String> = emptyList(),
    @SerialName("latestExternalVersionID") val latest: String = "",
)

@Serializable
data class VersionMetadata(val displayVersion: String = "", val releaseDate: String = "")

@Serializable
data class DownloadOutput(val output: String, val purchased: Boolean = false, val bytes: Long = 0)

@Serializable
data class DecryptOutput(
    val output: String,
    val report: String? = null,
    val encryptedImages: Int = 0,
    val decryptedPages: Long = 0,
    val sha256: String = "",
    val plaintextVerified: Boolean = false,
    val bytes: Long = 0,
)

@Serializable
data class AuthorizationStatus(
    val available: Boolean = false,
    val bytes: Long? = null,
    val error: String? = null,
    /** A Mac authorization (.fpauth) is imported. */
    val mac: Boolean = false,
    /** How many iPhone keys (ipadecrypt credentials) are imported. */
    val iphoneKeys: Int = 0,
)

@Serializable
data class Slice(val cpuType: Long = 0, val arch: String = "", val cryptid: Int? = null)

@Serializable
data class Encryption(val encrypted: Boolean = false, val slices: List<Slice> = emptyList(), val error: String? = null)

@Serializable
data class IpaInfo(
    val bundleId: String? = null,
    val name: String? = null,
    val shortVersion: String? = null,
    val buildVersion: String? = null,
    val minimumOsVersion: String? = null,
    val executable: String? = null,
    val bundleDirectory: String? = null,
    /** Main executable's slices. */
    val encryption: Encryption? = null,
    /** Whether any Mach-O image in the bundle (app, extensions, frameworks) is encrypted. */
    val encrypted: Boolean? = null,
    val machOImages: Int = 0,
    val encryptedImages: List<String> = emptyList(),
    val hasSinf: Boolean = false,
    val hasItunesMetadata: Boolean = false,
) {
    val isEncrypted: Boolean? get() = encrypted ?: encryption?.encrypted
}
