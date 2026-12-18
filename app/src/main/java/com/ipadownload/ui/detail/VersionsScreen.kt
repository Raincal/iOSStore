package com.ipadownload.ui.detail

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import android.app.Application
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Check
import androidx.compose.material.icons.rounded.History
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import androidx.lifecycle.viewmodel.compose.viewModel
import com.ipadownload.IpaApp
import com.ipadownload.core.EngineException
import com.ipadownload.core.ErrorFormatter
import com.ipadownload.core.VersionMetadata
import com.ipadownload.download.AppDownloadState
import com.ipadownload.download.DownloadMatcher
import com.ipadownload.ui.Actions
import com.ipadownload.ui.components.AppIcon
import com.ipadownload.ui.components.CenteredLoading
import com.ipadownload.ui.components.EmptyState
import com.ipadownload.ui.components.GetButton
import com.ipadownload.ui.components.PrimaryButton
import com.ipadownload.ui.components.SoftButton
import com.ipadownload.ui.components.StatusPill
import com.ipadownload.ui.components.TopBar
import com.ipadownload.ui.components.shortDate
import com.ipadownload.ui.theme.SectionLabel
import com.ipadownload.ui.theme.StatusColors
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

sealed interface MetaState {
    data object Loading : MetaState
    data class Loaded(val metadata: VersionMetadata) : MetaState
    data class Failed(val message: String) : MetaState
}

class VersionsViewModel(application: Application) : AndroidViewModel(application) {
    private val graph = (application as IpaApp).graph

    var ids by mutableStateOf<List<String>>(emptyList()); private set
    var latest by mutableStateOf(""); private set
    var loading by mutableStateOf(false); private set
    var error by mutableStateOf<EngineException?>(null); private set
    var otherError by mutableStateOf<String?>(null); private set
    var licensing by mutableStateOf(false); private set
    val metadata = mutableStateMapOf<String, MetaState>()
    private var appId = 0L
    private var bundleId = ""
    private var prefetch: Job? = null

    fun load(appId: Long, bundleId: String, force: Boolean = false) {
        if (!force && this.appId == appId && ids.isNotEmpty()) return
        this.appId = appId
        this.bundleId = bundleId
        if (graph.session.account.value == null) {
            otherError = getApplication<android.app.Application>().getString(R.string.versions_need_login)
            return
        }
        loading = true
        error = null
        otherError = null
        viewModelScope.launch {
            try {
                val list = graph.engine.versions(appId, bundleId)
                ids = list.ids.reversed()
                latest = list.latest
                prefetch?.cancel()
                prefetch = launch {
                    // Resolve display versions for the newest builds; older ones load on tap.
                    for (id in ids.take(8)) fetch(id)
                }
            } catch (e: EngineException) {
                error = e
            } catch (e: Exception) {
                otherError = e.message ?: e.toString()
            } finally {
                loading = false
            }
        }
    }

    fun request(id: String) {
        if (metadata[id] is MetaState.Loaded || metadata[id] == MetaState.Loading) return
        viewModelScope.launch { fetch(id) }
    }

    private suspend fun fetch(id: String) {
        if (metadata[id] is MetaState.Loaded) return
        metadata[id] = MetaState.Loading
        metadata[id] = try {
            MetaState.Loaded(graph.engine.versionMetadata(appId, bundleId, id))
        } catch (e: EngineException) {
            MetaState.Failed(e.title.ifBlank { e.message })
        }
    }

    fun acquireLicense() {
        licensing = true
        viewModelScope.launch {
            try {
                graph.engine.purchase(appId, bundleId)
                load(appId, bundleId, force = true)
            } catch (e: EngineException) {
                error = e
            } finally {
                licensing = false
            }
        }
    }
}

@Composable
fun VersionsScreen(actions: Actions, appId: Long, bundleId: String, name: String, icon: String?) {
    val vm: VersionsViewModel = viewModel(key = "versions-$appId")
    val tasks by actions.graph.downloads.tasks.collectAsState()
    LaunchedEffect(appId) { vm.load(appId, bundleId) }
    Column(Modifier.fillMaxSize()) {
        TopBar(
            title = stringResource(R.string.versions_title),
            subtitle = name,
            onBack = { actions.nav.popBackStack() },
            leading = { AppIcon(icon, 34.dp) },
        )
        when {
            vm.loading -> CenteredLoading(stringResource(R.string.versions_loading))
            vm.otherError != null -> EmptyState(vm.otherError!!, Icons.Rounded.Lock, title = stringResource(R.string.versions_need_login)) {
                if (actions.graph.session.account.value == null) {
                    PrimaryButton(stringResource(R.string.library_login_button), onClick = actions.requestLogin, modifier = Modifier.width(220.dp))
                } else {
                    SoftButton(stringResource(R.string.action_retry), onClick = { vm.load(appId, bundleId, force = true) }, modifier = Modifier.width(140.dp))
                }
            }
            vm.error != null -> {
                val error = vm.error!!
                val formatted = ErrorFormatter.format(
                    actions.context,
                    error,
                    actions.graph.session.account.value?.country,
                )
                EmptyState(formatted.reason, Icons.Rounded.History, title = formatted.headline) {
                    if (error.kind == "LicenseRequired") {
                        PrimaryButton(
                            if (vm.licensing) stringResource(R.string.detail_getting_license) else stringResource(R.string.versions_get_license_retry),
                            onClick = vm::acquireLicense,
                            loading = vm.licensing,
                            modifier = Modifier.width(240.dp),
                        )
                    } else if (error.needsSignIn || formatted.needsSignIn) {
                        PrimaryButton(stringResource(R.string.relogin), onClick = actions.requestLogin, modifier = Modifier.width(200.dp))
                    } else {
                        SoftButton(stringResource(R.string.action_retry), onClick = { vm.load(appId, bundleId, force = true) }, modifier = Modifier.width(140.dp))
                    }
                }
            }
            vm.ids.isEmpty() -> EmptyState(stringResource(R.string.versions_empty), Icons.Rounded.History)
            else -> LazyColumn {
                item {
                    Text(
                        stringResource(R.string.versions_count, vm.ids.size),
                        style = SectionLabel,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
                    )
                }
                items(vm.ids, key = { it }) { id ->
                    val meta = (vm.metadata[id] as? MetaState.Loaded)?.metadata
                    val downloadState = DownloadMatcher.stateFor(
                        tasks = tasks,
                        appId = appId,
                        bundleId = bundleId,
                        version = meta?.displayVersion.orEmpty(),
                        externalVersionId = id,
                    )
                    VersionRow(
                        id = id,
                        latest = id == vm.latest,
                        state = vm.metadata[id],
                        downloadState = downloadState,
                        onClick = { vm.request(id) },
                        onDownload = {
                            actions.download(appId, bundleId, name, icon, meta?.displayVersion.orEmpty(), externalVersionId = id)
                        },
                    )
                }
            }
        }
    }
}

@Composable
private fun VersionRow(
    id: String,
    latest: Boolean,
    state: MetaState?,
    downloadState: AppDownloadState,
    onClick: () -> Unit,
    onDownload: () -> Unit,
) {
    Row(
        Modifier
            .fillMaxWidth()
            .clickable(onClick = onClick)
            .padding(horizontal = 20.dp, vertical = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                val title = when (state) {
                    is MetaState.Loaded -> "v${state.metadata.displayVersion}"
                    else -> stringResource(R.string.versions_label, id)
                }
                Text(title, style = MaterialTheme.typography.titleMedium)
                if (latest) {
                    Spacer(Modifier.width(8.dp))
                    StatusPill(stringResource(R.string.versions_latest), StatusColors.success)
                }
            }
            when (state) {
                is MetaState.Loaded -> Text(
                    stringResource(R.string.versions_released_id, shortDate(state.metadata.releaseDate), id),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                is MetaState.Failed -> Text(state.message, style = MaterialTheme.typography.bodySmall, color = StatusColors.danger)
                MetaState.Loading -> Row(verticalAlignment = Alignment.CenterVertically) {
                    CircularProgressIndicator(Modifier.size(12.dp), strokeWidth = 1.5.dp, color = MaterialTheme.colorScheme.primary)
                    Spacer(Modifier.width(6.dp))
                    Text(stringResource(R.string.versions_querying), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                null -> Text(stringResource(R.string.versions_tap_to_load), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.outline)
            }
        }
        Spacer(Modifier.width(10.dp))
        when (downloadState) {
            AppDownloadState.Idle -> GetButton(stringResource(R.string.action_download), onClick = onDownload)
            is AppDownloadState.Queued -> GetButton(stringResource(R.string.btn_queued), onClick = onDownload, loading = true)
            is AppDownloadState.Downloading -> {
                val label = when {
                    downloadState.decrypting -> stringResource(R.string.btn_decrypting)
                    downloadState.percent != null -> "${downloadState.percent}%"
                    else -> stringResource(R.string.btn_downloading)
                }
                GetButton(label, onClick = onDownload, loading = true)
            }
            is AppDownloadState.Downloaded -> GetButton(
                stringResource(R.string.btn_downloaded),
                onClick = onDownload,
                icon = Icons.Rounded.Check,
                color = StatusColors.success,
            )
        }
    }
}
