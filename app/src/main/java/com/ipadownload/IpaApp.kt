package com.ipadownload

import android.app.Application
import android.util.Log
import com.ipadownload.core.Account
import com.ipadownload.core.AuthorizationStatus
import com.ipadownload.core.DeviceSecrets
import com.ipadownload.core.Engine
import com.ipadownload.core.EngineEvent
import com.ipadownload.core.EnvironmentManager
import com.ipadownload.core.IPhoneKeyMaker
import com.ipadownload.data.AppStoreApi
import com.ipadownload.data.Settings
import com.ipadownload.download.DownloadManager
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import java.util.concurrent.atomic.AtomicLong

class IpaApp : Application() {
    lateinit var graph: AppGraph
        private set
    private val appScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

    override fun onCreate() {
        super.onCreate()
        graph = AppGraph(this)
        // Eagerly restore the persisted Apple session on process start so an Activity
        // recreated after background process death does not stay stuck with account == null.
        appScope.launch { graph.session.ensureHydrated() }
    }
}

/** Manual dependency graph (the app is small enough not to need a DI framework). */
class AppGraph(app: Application) {
    val secrets = DeviceSecrets(app)
    val engine = Engine(app, secrets)
    val api = AppStoreApi(app)
    val settings = Settings(app)
    val session = Session(engine, settings)
    val downloads = DownloadManager(app, engine, settings)
    val environment = EnvironmentManager(app, engine, session, settings)
    val iphoneKeyMaker = IPhoneKeyMaker(app, this)
}

/** Signed-in Apple account and FairPlay authorization state. */
class Session(
    private val loadAccount: suspend () -> Account?,
    private val loadAuthorization: suspend () -> AuthorizationStatus,
    private val performLogin: suspend (email: String, password: String, code: String, onEvent: (EngineEvent) -> Unit) -> Account,
    private val performLogout: suspend () -> Unit,
    private val onAccountCountry: (String?) -> Unit,
    private val logWarning: (String, Throwable) -> Unit = { message, error -> Log.w(TAG, message, error) },
) {
    constructor(engine: Engine, settings: Settings) : this(
        loadAccount = { engine.account() },
        loadAuthorization = { engine.authorizationStatus() },
        performLogin = { email, password, code, onEvent -> engine.login(email, password, code, onEvent) },
        performLogout = { engine.logout() },
        onAccountCountry = { settings.followAccountCountry(it) },
    )

    private val refreshMutex = Mutex()
    private val mutationEpoch = AtomicLong(0)

    private val _account = MutableStateFlow<Account?>(null)
    val account: StateFlow<Account?> = _account.asStateFlow()

    private val _authorization = MutableStateFlow(AuthorizationStatus())
    val authorization: StateFlow<AuthorizationStatus> = _authorization.asStateFlow()

    private val _hydrated = MutableStateFlow(false)
    /** True once this process has completed at least one successful disk read (or sign-in/out). */
    val hydrated: StateFlow<Boolean> = _hydrated.asStateFlow()

    private val _hydrationError = MutableStateFlow<String?>(null)
    val hydrationError: StateFlow<String?> = _hydrationError.asStateFlow()

    /** Idempotent process-level restore of saved credentials and FairPlay status. */
    suspend fun ensureHydrated(): Boolean {
        if (_hydrated.value) return true
        return refreshMutex.withLock {
            if (_hydrated.value) return@withLock true
            refreshLocked()
        }
    }

    /** Re-reads saved credentials and FairPlay status from the native engine. */
    suspend fun refresh(): Boolean = refreshMutex.withLock { refreshLocked() }

    private suspend fun refreshLocked(): Boolean {
        val startEpoch = mutationEpoch.get()
        val loaded = try {
            loadAccount()
        } catch (e: CancellationException) {
            throw e
        } catch (e: Throwable) {
            logWarning("Failed to load saved Apple account", e)
            _hydrationError.value = e.message ?: e.toString()
            return false
        }
        val auth = try {
            loadAuthorization()
        } catch (e: CancellationException) {
            throw e
        } catch (e: Throwable) {
            logWarning("Failed to read FairPlay authorization status", e)
            _authorization.value
        }
        if (mutationEpoch.get() == startEpoch) {
            _account.value = loaded
            onAccountCountry(loaded?.country)
            _authorization.value = auth
            _hydrationError.value = null
            _hydrated.value = true
        }
        return true
    }

    suspend fun refreshAuthorization() {
        try {
            _authorization.value = loadAuthorization()
        } catch (e: CancellationException) {
            throw e
        } catch (e: Throwable) {
            logWarning("Failed to read FairPlay authorization status", e)
        }
    }

    suspend fun login(email: String, password: String, code: String, onEvent: (EngineEvent) -> Unit): Account {
        val account = performLogin(email, password, code, onEvent)
        mutationEpoch.incrementAndGet()
        _account.value = account
        onAccountCountry(account.country)
        _hydrationError.value = null
        _hydrated.value = true
        refreshAuthorization()
        return account
    }

    suspend fun logout() {
        performLogout()
        mutationEpoch.incrementAndGet()
        _account.value = null
        _hydrationError.value = null
        _hydrated.value = true
    }

    companion object {
        private const val TAG = "IpaSession"
    }
}
