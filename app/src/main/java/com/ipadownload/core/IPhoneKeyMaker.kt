package com.ipadownload.core

import android.content.Context
import com.ipadownload.AppGraph
import com.ipadownload.download.DownloadService
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.runInterruptible
import kotlinx.coroutines.withContext
import kotlinx.serialization.Serializable
import kotlinx.serialization.json.Json
import java.io.File
import java.util.concurrent.TimeUnit

/**
 * Makes the 16-byte iPhone key for the signed-in account straight from a jailbroken
 * iPhone, then imports it. It runs the bundled `libiosstore_mint.so`, which is
 * ipadecrypt's credential minting built for Android (see scripts/build-minter.sh).
 * The iPhone must be signed in to the same Apple ID, have at least one App Store app
 * from it installed, and have OpenSSH running.
 */
object IPhoneKeyMaker {
    private const val PROGRAM = "libiosstore_mint.so"
    private const val MAX_RUN_MS = 11 * 60 * 1000L
    private val json = Json { ignoreUnknownKeys = true }

    @Serializable
    private data class Request(
        val host: String,
        val port: Int,
        val user: String,
        val password: String,
        val dsid: String,
    )

    @Serializable
    private data class Response(
        val step: String? = null,
        val detail: String? = null,
        val credential: String? = null,
        val error: String? = null,
    )

    /** One step of making the key, as the iPhone side reports it. */
    enum class Step { Connect, Connected, Upload, Identify, FindApp, FoundApp, RestartFairPlay, ReadKey, Cleanup, Import }

    private val _running = MutableStateFlow(false)

    /** True while a key is being made; DownloadService stays in the foreground for it. */
    val running: StateFlow<Boolean> = _running

    private fun program(context: Context) = File(context.applicationInfo.nativeLibraryDir, PROGRAM)

    /** False in builds made without Go, where the key maker isn't bundled. */
    fun available(context: Context): Boolean = program(context).canExecute()

    suspend fun make(
        context: Context,
        graph: AppGraph,
        host: String,
        port: Int,
        user: String,
        password: String,
        onStep: (Step, String) -> Unit = { _, _ -> },
    ) {
        // Android kills helper programs of background apps, for example when the
        // screen locks. Running as a foreground service (like downloads) prevents that.
        // A wake lock and Wi-Fi lock keep the CPU and network up while the screen is off.
        val wake = context.getSystemService(android.os.PowerManager::class.java)
            .newWakeLock(android.os.PowerManager.PARTIAL_WAKE_LOCK, "iOSStore:iphone-key")
        @Suppress("DEPRECATION")
        val wifi = context.applicationContext.getSystemService(android.net.wifi.WifiManager::class.java)
            ?.createWifiLock(android.net.wifi.WifiManager.WIFI_MODE_FULL_HIGH_PERF, "iOSStore:iphone-key")
        _running.value = true
        DownloadService.start(context)
        wake.acquire(MAX_RUN_MS)
        runCatching { wifi?.acquire() }
        try {
            makeInForeground(context, graph, host, port, user, password, onStep)
        } finally {
            runCatching { if (wifi?.isHeld == true) wifi.release() }
            if (wake.isHeld) wake.release()
            _running.value = false
        }
    }

    private suspend fun makeInForeground(
        context: Context,
        graph: AppGraph,
        host: String,
        port: Int,
        user: String,
        password: String,
        onStep: (Step, String) -> Unit,
    ) {
        val dsid = graph.session.account.value?.directoryServicesId.orEmpty()
        val request = json.encodeToString(Request.serializer(), Request(host.trim(), port, user.trim(), password, dsid))
        val credential = withContext(Dispatchers.IO) {
            run(context, request) { step, detail -> withContext(Dispatchers.Main) { onStep(step, detail) } }
        }
        onStep(Step.Import, "")
        val staged = File(context.cacheDir, "iphone-key-${System.nanoTime()}.bin")
        try {
            withContext(Dispatchers.IO) {
                staged.outputStream().use { it.write(credential) }
                staged.setReadable(false, false)
                staged.setReadable(true, true)
            }
            FairPlayImporter.importFromFile(graph, staged, deleteSourceOnSuccess = true)
        } finally {
            credential.fill(0)
            runCatching { staged.delete() }
        }
    }

    private fun stepOf(name: String): Step? = when (name) {
        "connect" -> Step.Connect
        "connected" -> Step.Connected
        "upload" -> Step.Upload
        "identify" -> Step.Identify
        "find_app" -> Step.FindApp
        "found_app" -> Step.FoundApp
        "restart_fairplay" -> Step.RestartFairPlay
        "read_key" -> Step.ReadKey
        "cleanup" -> Step.Cleanup
        else -> null
    }

    private suspend fun run(context: Context, request: String, onStep: suspend (Step, String) -> Unit): ByteArray {
        val process = ProcessBuilder(program(context).absolutePath)
            .directory(context.cacheDir)
            .redirectErrorStream(false)
            .start()
        try {
            process.outputStream.use { it.write(request.toByteArray()) }
            val stderr = StringBuilder()
            val drain = Thread { runCatching { stderr.append(process.errorStream.bufferedReader().readText()) } }
            drain.start()
            val reader = process.inputStream.bufferedReader()
            var response: Response? = null
            while (true) {
                val line = runInterruptible { reader.readLine() } ?: break
                val message = runCatching { json.decodeFromString(Response.serializer(), line.trim()) }.getOrNull() ?: continue
                val step = message.step?.let(::stepOf)
                if (step != null) onStep(step, message.detail.orEmpty())
                else if (message.step == null) response = message
            }
            runInterruptible { process.waitFor(30, TimeUnit.SECONDS) }
            drain.join(2_000)
            if (response == null) {
                throw IllegalStateException(stderr.toString().trim().ifEmpty { "key maker gave no answer" })
            }
            response.error?.let { throw IllegalStateException(it) }
            val hex = response.credential ?: throw IllegalStateException("key maker gave no key")
            require(hex.length == 32) { "key maker gave a ${hex.length / 2}-byte key" }
            return ByteArray(16) { hex.substring(it * 2, it * 2 + 2).toInt(16).toByte() }
        } finally {
            process.destroy()
        }
    }
}
