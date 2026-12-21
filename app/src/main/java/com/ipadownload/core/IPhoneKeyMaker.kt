package com.ipadownload.core

import android.app.Application
import android.content.Context
import android.widget.Toast
import com.ipadownload.AppGraph
import com.ipadownload.R
import com.ipadownload.download.DownloadService
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.runInterruptible
import kotlinx.coroutines.withContext
import kotlinx.serialization.Serializable
import kotlinx.serialization.json.Json
import java.io.File
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

/**
 * Makes the 16-byte iPhone key for the signed-in account straight from a jailbroken
 * iPhone, then imports it. It runs the bundled `libiosstore_mint.so`, which is
 * ipadecrypt's credential minting built for Android (see scripts/build-minter.sh).
 * The iPhone must be signed in to the same Apple ID, have at least one App Store app
 * from it installed, and have OpenSSH running.
 *
 * Owned by [AppGraph] with an application-scoped coroutine so configuration changes
 * or navigating away from the dialog never kill an in-progress run.
 */
class IPhoneKeyMaker(
    private val app: Application,
    private val graph: AppGraph,
) {
    /** One step of making the key, as the iPhone side reports it. */
    enum class Step { Connect, Connected, Upload, Identify, FindApp, FoundApp, RestartFairPlay, ReadKey, Cleanup, Import }

    enum class ErrorKind { Login, Reach, Sudo, Other }

    data class State(
        val running: Boolean = false,
        val host: String = "",
        val step: Step? = null,
        val connected: Boolean = false,
        val appName: String = "",
        val error: String? = null,
        val completedEpoch: Long = 0L,
    )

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

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private val _state = MutableStateFlow(State())
    val state: StateFlow<State> = _state.asStateFlow()

    private val _running = MutableStateFlow(false)
    /** True while a key is being made; DownloadService stays in the foreground for it. */
    val running: StateFlow<Boolean> = _running.asStateFlow()

    private var activeJob: Job? = null
    private val activeProcess = AtomicReference<Process?>(null)

    fun clearError() {
        _state.update { if (it.running) it else it.copy(error = null, step = null, connected = false, appName = "") }
    }

    /** Starts making a key if no run is already active. Returns false if a run is in progress. */
    fun start(host: String, port: Int, user: String, password: String): Boolean {
        if (_state.value.running || activeJob?.isActive == true) return false
        val trimmedHost = host.trim()
        val trimmedUser = user.trim()
        _running.value = true
        _state.update {
            it.copy(
                running = true,
                host = trimmedHost,
                step = Step.Connect,
                connected = false,
                appName = "",
                error = null,
            )
        }
        activeJob = scope.launch {
            // Android kills helper programs of background apps, for example when the
            // screen locks. Running as a foreground service (like downloads) prevents that.
            // A wake lock and Wi-Fi lock keep the CPU and network up while the screen is off.
            val wake = app.getSystemService(android.os.PowerManager::class.java)
                .newWakeLock(android.os.PowerManager.PARTIAL_WAKE_LOCK, "iOSStore:iphone-key")
            @Suppress("DEPRECATION")
            val wifi = app.getSystemService(android.net.wifi.WifiManager::class.java)
                ?.createWifiLock(android.net.wifi.WifiManager.WIFI_MODE_FULL_HIGH_PERF, "iOSStore:iphone-key")
            DownloadService.start(app)
            wake.acquire(MAX_RUN_MS)
            runCatching { wifi?.acquire() }
            try {
                makeInForeground(trimmedHost, port, trimmedUser, password)
                _state.update {
                    it.copy(
                        running = false,
                        error = null,
                        step = null,
                        connected = false,
                        appName = "",
                        completedEpoch = it.completedEpoch + 1,
                    )
                }
                Toast.makeText(app, app.getString(R.string.iphone_key_ok), Toast.LENGTH_SHORT).show()
            } catch (e: CancellationException) {
                _state.update {
                    it.copy(running = false, error = null, step = null, connected = false, appName = "")
                }
                throw e
            } catch (e: EngineException) {
                _state.update { it.copy(running = false, error = e.display) }
            } catch (e: Exception) {
                val msg = formatError(app, e.message ?: e.toString(), trimmedHost)
                _state.update { it.copy(running = false, error = msg) }
            } finally {
                runCatching { if (wifi?.isHeld == true) wifi.release() }
                if (wake.isHeld) wake.release()
                _running.value = false
                activeJob = null
            }
        }
        return true
    }

    /**
     * Cancels an active run. Sends SIGTERM to the minter so it can clean up its temp dirs
     * on the iPhone, and escalates to SIGKILL if it doesn't exit within [CANCEL_GRACE_SEC]s.
     */
    fun cancel() {
        val job = activeJob
        val process = activeProcess.get()
        job?.cancel()
        if (process != null) {
            scope.launch(Dispatchers.IO) {
                terminateProcess(process)
            }
        }
    }

    private suspend fun makeInForeground(
        host: String,
        port: Int,
        user: String,
        password: String,
    ) {
        val dsid = graph.session.account.value?.directoryServicesId.orEmpty()
        val request = json.encodeToString(Request.serializer(), Request(host, port, user, password, dsid))
        val credential = withContext(Dispatchers.IO) {
            runProcess(request) { step, detail ->
                _state.update { current ->
                    when (step) {
                        Step.Connected -> current.copy(connected = true, step = Step.Upload)
                        Step.FoundApp -> current.copy(appName = detail.removeSuffix(".app"))
                        else -> current.copy(step = step)
                    }
                }
            }
        }
        _state.update { it.copy(step = Step.Import) }
        val staged = File(app.cacheDir, "iphone-key-${System.nanoTime()}.bin")
        try {
            withContext(Dispatchers.IO) {
                staged.outputStream().use { it.write(credential) }
                staged.setReadable(false, false)
                staged.setReadable(true, true)
            }
            FairPlayImporter.importFromFile(app, graph, staged, deleteSourceOnSuccess = true)
        } finally {
            credential.fill(0)
            runCatching { staged.delete() }
        }
    }

    private suspend fun runProcess(request: String, onStep: (Step, String) -> Unit): ByteArray {
        val process = ProcessBuilder(program(app).absolutePath)
            .directory(app.cacheDir)
            .redirectErrorStream(false)
            .start()
        activeProcess.set(process)
        try {
            process.outputStream.use { it.write(request.toByteArray()) }
            val stderr = StringBuilder()
            val drain = Thread {
                runCatching { stderr.append(process.errorStream.bufferedReader().readText()) }
            }.apply {
                isDaemon = true
                start()
            }
            val reader = process.inputStream.bufferedReader()
            var response: Response? = null
            while (true) {
                val line = runInterruptible { reader.readLine() } ?: break
                val message = runCatching { json.decodeFromString(Response.serializer(), line.trim()) }.getOrNull()
                    ?: continue
                val step = message.step?.let(::parseStep)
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
            return parseHexCredential(hex)
        } finally {
            activeProcess.compareAndSet(process, null)
            terminateProcess(process)
        }
    }

    private fun terminateProcess(process: Process) {
        runCatching {
            if (process.isAlive) {
                process.destroy()
                if (!process.waitFor(CANCEL_GRACE_SEC, TimeUnit.SECONDS) && process.isAlive) {
                    process.destroyForcibly()
                    process.waitFor(2, TimeUnit.SECONDS)
                }
            }
        }
        runCatching { process.inputStream.close() }
        runCatching { process.errorStream.close() }
        runCatching { process.outputStream.close() }
    }

    companion object {
        private const val PROGRAM = "libiosstore_mint.so"
        private const val MAX_RUN_MS = 11 * 60 * 1000L
        private const val CANCEL_GRACE_SEC = 5L
        private val json = Json { ignoreUnknownKeys = true }

        private fun program(context: Context) = File(context.applicationInfo.nativeLibraryDir, PROGRAM)

        /** False in builds made without Go, where the key maker isn't bundled. */
        fun available(context: Context): Boolean = program(context).canExecute()

        fun parseStep(name: String): Step? = when (name) {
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

        fun parsePort(raw: String): Int? {
            val trimmed = raw.trim()
            if (trimmed.isEmpty()) return 22
            return trimmed.toIntOrNull()?.takeIf { it in 1..65535 }
        }

        fun parseHexCredential(hex: String): ByteArray {
            require(hex.length == 32) { "key maker gave a ${hex.length / 2}-byte key" }
            return ByteArray(16) { hex.substring(it * 2, it * 2 + 2).toInt(16).toByte() }
        }

        fun classifyError(raw: String): ErrorKind = when {
            "unable to authenticate" in raw -> ErrorKind.Login
            "i/o timeout" in raw || "connection refused" in raw || "no route to host" in raw ||
                "network is unreachable" in raw -> ErrorKind.Reach
            "incorrect password attempt" in raw || "Sorry, try again" in raw -> ErrorKind.Sudo
            else -> ErrorKind.Other
        }

        fun formatError(context: Context, raw: String, host: String): String = when (classifyError(raw)) {
            ErrorKind.Login -> context.getString(R.string.iphone_key_err_login)
            ErrorKind.Reach -> context.getString(R.string.iphone_key_err_reach, host)
            ErrorKind.Sudo -> context.getString(R.string.iphone_key_err_sudo)
            ErrorKind.Other -> raw
        }
    }
}
