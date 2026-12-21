package com.ipadownload.core

import android.content.Context
import com.ipadownload.Session
import com.ipadownload.data.Settings
import com.ipadownload.idroid.IDroid
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

enum class StepState { Pending, Running, Done, Failed, Info }

data class SetupStep(
    val id: String,
    val title: String,
    val state: StepState = StepState.Pending,
    val detail: String = "",
    val optional: Boolean = false,
)

data class EnvironmentState(
    val steps: List<SetupStep> = emptyList(),
    val running: Boolean = false,
    val ready: Boolean = false,
    /** True when this run downloads/verifies from scratch (the user should review it). */
    val fullRun: Boolean = false,
    val transferred: Long = 0,
    val assetTotal: Long = 0,
    val error: String? = null,
    val errorDetail: String? = null,
    val generation: Int = 0,
)

/**
 * Application-scoped environment preparation, so leaving the screen never
 * cancels the one-time framework download.
 */
class EnvironmentManager(
    private val context: Context,
    private val engine: Engine,
    private val session: Session,
    private val settings: Settings,
) {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private val _state = MutableStateFlow(EnvironmentState())
    val state: StateFlow<EnvironmentState> = _state.asStateFlow()
    private var job: Job? = null

    /** Start (or restart with [forceFull]) unless a run is already in progress. */
    fun start(forceFull: Boolean = false) {
        if (_state.value.running) return
        if (_state.value.ready && !forceFull) return
        val full = forceFull || settings.preparedVersion != Settings.ENVIRONMENT_VERSION
        _state.value = EnvironmentState(
            steps = steps(full),
            running = true,
            fullRun = full,
            generation = _state.value.generation + 1,
        )
        com.ipadownload.download.DownloadService.start(context)
        job = scope.launch { run(full) }
    }

    fun cancel() {
        job?.cancel()
    }

    private fun steps(verifySigner: Boolean) = buildList {
        add(SetupStep("native", "原生引擎库 (libipaengine / libunicorn)"))
        add(SetupStep("runtime", "ARM64 模拟引擎 (Unicorn)"))
        add(SetupStep("identity", "设备标识 (Store GUID)"))
        add(SetupStep("assets", "Apple 系统框架 (CoreFP / commerce / AMS)"))
        if (verifySigner) add(SetupStep("signer", "Apple 请求签名会话 (SAP)"))
        add(SetupStep("account", "Apple 账号"))
        add(SetupStep("authorization", "FairPlay 解密授权", optional = true))
        add(SetupStep("idroid", "iDroid 安装目标", optional = true))
    }

    private fun set(id: String, state: StepState, detail: String = "") {
        _state.update { current ->
            current.copy(steps = current.steps.map { if (it.id == id) it.copy(state = state, detail = detail) else it })
        }
    }

    private suspend fun run(verifySigner: Boolean) {
        try {
            set("native", StepState.Running, "加载中")
            engine.ensureInitialized()
            set("native", StepState.Done, "已加载")
            val status = engine.environmentStatus()
            _state.update { it.copy(assetTotal = status.assets.bytes) }
            engine.prepareEnvironment(verifySigner) { event ->
                when (event) {
                    is EngineEvent.Step -> {
                        val state = when (event.state) {
                            "running" -> StepState.Running
                            "done" -> StepState.Done
                            "failed" -> StepState.Failed
                            else -> StepState.Info
                        }
                        set(event.id, state, translate(event.id, state, event.detail))
                    }
                    is EngineEvent.Transfer -> _state.update { it.copy(transferred = event.bytes) }
                    else -> {}
                }
            }
            if (verifySigner) settings.preparedVersion = Settings.ENVIRONMENT_VERSION

            set("account", StepState.Running, "读取")
            val accountLoaded = session.refresh()
            val account = session.account.value
            set(
                "account",
                when {
                    !accountLoaded -> StepState.Failed
                    account != null -> StepState.Done
                    else -> StepState.Info
                },
                when {
                    !accountLoaded -> session.hydrationError.value ?: "读取账号失败"
                    account != null -> "${account.email} · ${account.country ?: account.storeFront}"
                    else -> "未登录，下一步登录"
                },
            )
            val authorization = session.authorization.value
            set(
                "authorization",
                if (authorization.available) StepState.Done else StepState.Info,
                if (authorization.available) "已导入，下载后自动解密" else "未导入（可稍后在「我的」中导入 .fpauth 或从越狱 iPhone 生成密钥）",
            )
            val idroid = IDroid.info(context)
            set(
                "idroid",
                if (idroid.installed) StepState.Done else StepState.Info,
                if (idroid.installed) "已安装 ${idroid.versionName.orEmpty()}" else "未检测到 iDroid（dev.idroid.panel）",
            )
            _state.update { it.copy(ready = true) }
        } catch (e: EngineException) {
            fail(e.display, e.detail)
        } catch (e: kotlinx.coroutines.CancellationException) {
            fail("已取消", null)
        } catch (e: Exception) {
            fail(e.message ?: e.toString(), null)
        } finally {
            _state.update { it.copy(running = false) }
        }
    }

    private fun fail(message: String, detail: String?) {
        _state.update { current ->
            current.copy(
                steps = current.steps.map { if (it.state == StepState.Running) it.copy(state = StepState.Failed) else it },
                error = message,
                errorDetail = detail?.takeIf { it.isNotBlank() },
            )
        }
    }

    private fun translate(id: String, state: StepState, detail: String): String = when {
        state == StepState.Failed -> detail
        id == "assets" && state == StepState.Running && detail.contains("ADI verification") ->
            "下载 Apple Store 设备验证库 (CoreADI，约 2 MB)"
        id == "assets" && state == StepState.Running && detail.startsWith("Downloading") ->
            "首次运行：从 Apple 镜像中按需提取框架与验证库"
        id == "assets" && state == StepState.Running -> "校验本地缓存"
        id == "assets" && state == StepState.Done -> detail.replace("frameworks verified", "个框架与验证库 SHA-256 校验通过")
        id == "runtime" && state == StepState.Done -> detail.replace("loaded", "已就绪")
        id == "signer" && state == StepState.Running -> "连接 Apple 签名与验证服务"
        id == "signer" && state == StepState.Done -> detail.replace("session ready", "会话已建立")
        state == StepState.Running -> "进行中"
        else -> detail
    }
}
