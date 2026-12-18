package com.ipadownload.core

import android.content.Context
import android.util.Log
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.awaitCancellation
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.boolean
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.decodeFromJsonElement
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.long
import kotlinx.serialization.json.longOrNull
import kotlinx.serialization.json.put
import java.io.File
import java.util.concurrent.atomic.AtomicLong

/**
 * Coroutine facade over the native C++ engine (libipaengine.so).
 *
 * Blocking native calls run on [Dispatchers.IO]; cancelling the calling coroutine
 * asks the engine to stop at its next safe boundary.
 */
class Engine(private val context: Context, private val secrets: DeviceSecrets) {
    val json = Json { ignoreUnknownKeys = true; explicitNulls = false; coerceInputValues = true }
    private val operations = AtomicLong(1)
    private val initLock = Mutex()
    @Volatile private var initialized = false

    val stateDir: File get() = File(context.filesDir, "engine")
    /** Durable (not system-cleared) location for the ~120 MB of Apple frameworks. */
    val cacheDir: File get() = File(context.noBackupFilesDir, "engine-cache")

    suspend fun ensureInitialized() {
        if (initialized) return
        initLock.withLock {
            if (initialized) return
            NativeBridge.loadError?.let {
                throw EngineException("Unavailable", "原生引擎加载失败", it.message ?: it.toString())
            }
            val config = buildJsonObject {
                put("stateDir", stateDir.absolutePath)
                put("cacheDir", cacheDir.absolutePath)
                put("hardwareMac", secrets.hardwareMac)
                put("passphrase", secrets.credentialPassphrase)
            }
            withContext(Dispatchers.IO) { unwrap("init", NativeBridge.init(config.toString())) }
            initialized = true
        }
    }

    suspend fun call(
        method: String,
        args: JsonObject = JsonObject(emptyMap()),
        onEvent: ((EngineEvent) -> Unit)? = null,
    ): JsonElement {
        ensureInitialized()
        val id = operations.getAndIncrement()
        val listener = onEvent?.let { callback ->
            NativeListener { raw -> parseEvent(raw)?.let(callback) }
        }
        return coroutineScope {
            val watcher = launch {
                try {
                    awaitCancellation()
                } finally {
                    NativeBridge.cancel(id)
                }
            }
            try {
                withContext(Dispatchers.IO) {
                    unwrap(method, NativeBridge.call(method, args.toString(), id, listener))
                }
            } finally {
                watcher.cancel()
            }
        }
    }

    private fun unwrap(method: String, raw: String): JsonElement {
        val envelope = json.parseToJsonElement(raw).jsonObject
        if (envelope["ok"]?.jsonPrimitive?.boolean == true) return envelope["value"] ?: JsonNull
        val error = envelope["error"]?.jsonObject
        fun field(name: String) = error?.get(name)?.jsonPrimitive?.content.orEmpty()
        val exception = EngineException(field("kind"), field("title"), field("message"), field("action"), field("detail"))
        if (!exception.needsVerificationCode && !exception.cancelled) {
            Log.w(
                "IpaEngine",
                "method=$method kind=${exception.kind} title=${exception.title} detail=${exception.detail.take(240)}",
            )
        }
        throw exception
    }

    private fun parseEvent(raw: String): EngineEvent? = runCatching {
        val event = json.parseToJsonElement(raw).jsonObject
        fun text(name: String) = event[name]?.jsonPrimitive?.content.orEmpty()
        when (text("type")) {
            "progress" -> EngineEvent.Progress(
                text("stage"), text("label"),
                event["completed"]?.jsonPrimitive?.longOrNull ?: 0,
                event["total"]?.jsonPrimitive?.longOrNull,
            )
            "step" -> EngineEvent.Step(text("id"), text("state"), text("detail"))
            "transfer" -> EngineEvent.Transfer(text("id"), event["bytes"]?.jsonPrimitive?.long ?: 0)
            else -> null
        }
    }.getOrNull()

    private inline fun <reified T> JsonElement.decode(): T = json.decodeFromJsonElement(this)

    // --- Environment -------------------------------------------------------

    suspend fun environmentStatus(): EnvironmentStatus = call("environmentStatus").decode()

    suspend fun prepareEnvironment(verifySigner: Boolean, onEvent: (EngineEvent) -> Unit): JsonElement =
        call("prepareEnvironment", buildJsonObject { put("verifySigner", verifySigner) }, onEvent)

    // --- Account -----------------------------------------------------------

    suspend fun login(email: String, password: String, code: String, onEvent: ((EngineEvent) -> Unit)? = null): Account =
        call("login", buildJsonObject {
            put("email", email); put("password", password); put("code", code)
        }, onEvent).decode()

    suspend fun account(): Account? {
        val value = call("account")
        return if (value is JsonNull) null else value.decode()
    }

    suspend fun logout() {
        call("logout")
    }

    // --- Store -------------------------------------------------------------

    private fun appArgs(appId: Long, bundleId: String) = buildJsonObject {
        put("appId", appId); put("bundleId", bundleId)
    }

    /** Returns true when the account already owned the app. */
    suspend fun purchase(appId: Long, bundleId: String = ""): Boolean =
        call("purchase", appArgs(appId, bundleId)).jsonObject["alreadyOwned"]?.jsonPrimitive?.boolean ?: false

    suspend fun purchases(page: Int, limit: Int): PurchasesPage =
        call("purchases", buildJsonObject { put("page", page); put("limit", limit) }).decode()

    suspend fun versions(appId: Long, bundleId: String = ""): VersionList =
        call("versions", appArgs(appId, bundleId)).decode()

    suspend fun versionMetadata(appId: Long, bundleId: String, versionId: String): VersionMetadata =
        call("versionMetadata", buildJsonObject {
            put("appId", appId); put("bundleId", bundleId); put("versionId", versionId)
        }).decode()

    suspend fun download(
        appId: Long,
        bundleId: String,
        externalVersionId: String,
        outputDir: File,
        acquireLicense: Boolean,
        onEvent: (EngineEvent) -> Unit,
    ): DownloadOutput = call("download", buildJsonObject {
        put("appId", appId)
        put("bundleId", bundleId)
        put("externalVersionId", externalVersionId)
        put("outputDir", outputDir.absolutePath)
        put("purchase", acquireLicense)
    }, onEvent).decode()

    // --- FairPlay ------------------------------------------------------------

    suspend fun authorizationStatus(): AuthorizationStatus = call("authorizationStatus").decode()

    suspend fun importAuthorization(file: File, replace: Boolean) {
        call("importAuthorization", buildJsonObject { put("path", file.absolutePath); put("replace", replace) })
    }

    suspend fun removeAuthorization() {
        call("removeAuthorization")
    }

    suspend fun decrypt(input: File, output: File, report: File?, onEvent: (EngineEvent) -> Unit): DecryptOutput =
        call("decrypt", buildJsonObject {
            put("input", input.absolutePath)
            put("output", output.absolutePath)
            put("report", report?.absolutePath ?: "")
        }, onEvent).decode()

    suspend fun inspectIpa(file: File): IpaInfo =
        call("inspectIpa", buildJsonObject { put("path", file.absolutePath) }).decode()
}
