package com.ipadownload.ui.library

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import android.app.Application
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.LocalMall
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.SearchOff
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.pulltorefresh.PullToRefreshBox
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import androidx.lifecycle.viewmodel.compose.viewModel
import com.ipadownload.IpaApp
import com.ipadownload.core.EngineException
import com.ipadownload.core.ErrorFormatter
import com.ipadownload.core.OwnedApp
import com.ipadownload.data.StoreApp
import com.ipadownload.download.DownloadMatcher
import com.ipadownload.ui.Actions
import com.ipadownload.ui.components.AppRow
import com.ipadownload.ui.components.CenteredLoading
import com.ipadownload.ui.components.EmptyState
import com.ipadownload.ui.components.ErrorState
import com.ipadownload.ui.components.HeaderIconButton
import com.ipadownload.ui.components.PrimaryButton
import com.ipadownload.ui.components.SearchablePageHeader
import com.ipadownload.ui.components.SoftButton
import com.ipadownload.ui.components.shortDate
import kotlinx.coroutines.launch

class LibraryViewModel(application: Application) : AndroidViewModel(application) {
    private val graph = (application as IpaApp).graph

    var apps by mutableStateOf<List<OwnedApp>>(emptyList()); private set
    var total by mutableStateOf(0); private set
    var page by mutableStateOf(0); private set
    var loading by mutableStateOf(false); private set
    var error by mutableStateOf<EngineException?>(null); private set
    var otherError by mutableStateOf<String?>(null); private set
    var filter by mutableStateOf("")
    val details = mutableStateMapOf<Long, StoreApp>()
    private var account: String? = null

    val exhausted get() = page > 0 && apps.size >= total

    fun ensure(email: String?) {
        if (email == null) {
            if (account != null) filter = ""
            apps = emptyList(); total = 0; page = 0; account = null
            return
        }
        if (account == email && page > 0) return
        if (account != email) filter = ""
        account = email
        reload()
    }

    fun reload() {
        apps = emptyList()
        page = 0
        total = 0
        more()
    }

    fun more() {
        if (loading) return
        loading = true
        error = null
        otherError = null
        viewModelScope.launch {
            try {
                val result = graph.engine.purchases(page + 1, PAGE)
                apps = (apps + result.apps).distinctBy { it.id }
                total = result.totalCount
                page = result.page
                enrich(result.apps.map { it.id })
            } catch (e: EngineException) {
                error = e
            } catch (e: Exception) {
                otherError = e.message ?: e.toString()
            } finally {
                loading = false
            }
        }
    }

    private suspend fun enrich(ids: List<Long>) {
        val country = graph.session.account.value?.country ?: graph.settings.country.value
        runCatching { graph.api.lookupIds(ids, country) }.getOrNull()?.forEach { details[it.trackId] = it }
    }

    companion object {
        const val PAGE = 100
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun LibraryScreen(actions: Actions) {
    val vm: LibraryViewModel = viewModel()
    val account by actions.graph.session.account.collectAsState()
    val tasks by actions.graph.downloads.tasks.collectAsState()
    val focus = LocalFocusManager.current
    val keyboard = LocalSoftwareKeyboardController.current
    var searchExpanded by rememberSaveable { mutableStateOf(false) }
    var pendingFocus by remember { mutableStateOf(false) }
    val searching = searchExpanded || vm.filter.isNotEmpty()
    LaunchedEffect(account?.email) { vm.ensure(account?.email) }

    fun openSearch() {
        searchExpanded = true
        pendingFocus = true
    }

    fun exitSearch() {
        vm.filter = ""
        focus.clearFocus()
        keyboard?.hide()
        pendingFocus = false
        searchExpanded = false
    }

    BackHandler(enabled = searching) { exitSearch() }

    Column(Modifier.fillMaxSize()) {
        SearchablePageHeader(
            title = stringResource(R.string.library_title),
            subtitle = if (account != null && vm.total > 0) stringResource(R.string.library_subtitle, vm.total) else null,
            searching = searching,
            query = vm.filter,
            onQueryChange = { vm.filter = it },
            placeholder = stringResource(R.string.library_filter),
            onStartSearch = ::openSearch,
            onCloseSearch = ::exitSearch,
            onClearQuery = { vm.filter = "" },
            onSearch = {
                focus.clearFocus()
                keyboard?.hide()
            },
            autoFocus = pendingFocus,
            onAutoFocusConsumed = { pendingFocus = false },
        ) {
            if (account != null) {
                HeaderIconButton(
                    icon = Icons.Rounded.Refresh,
                    contentDescription = stringResource(R.string.library_refresh),
                    onClick = vm::reload,
                    enabled = !vm.loading,
                )
            }
        }
        if (account == null) {
            EmptyState(
                stringResource(R.string.library_not_signed_in),
                Icons.Rounded.LocalMall,
                title = stringResource(R.string.library_not_signed_in_title),
            ) {
                PrimaryButton(stringResource(R.string.library_login_button), onClick = actions.requestLogin, modifier = Modifier.width(220.dp))
            }
            return@Column
        }
        val error = vm.error
        Box(Modifier.weight(1f)) {
            when {
                vm.apps.isEmpty() && vm.loading -> CenteredLoading(stringResource(R.string.library_reading))
                vm.apps.isEmpty() && error != null -> {
                    val formatted = ErrorFormatter.format(actions.context, error, account?.country)
                    EmptyState(formatted.reason, Icons.Rounded.LocalMall, title = formatted.headline) {
                        if (error.needsSignIn || formatted.needsSignIn) PrimaryButton(stringResource(R.string.relogin), onClick = actions.requestLogin, modifier = Modifier.width(200.dp))
                        else SoftButton(stringResource(R.string.action_retry), onClick = vm::reload, modifier = Modifier.width(140.dp))
                    }
                }
                vm.apps.isEmpty() && vm.otherError != null -> ErrorState(vm.otherError!!, vm::reload)
                vm.apps.isEmpty() -> EmptyState(stringResource(R.string.library_empty), Icons.Rounded.LocalMall, title = stringResource(R.string.library_empty_title))
                else -> {
                    val query = vm.filter.trim()
                    val shown = vm.apps.filter {
                        query.isEmpty() || it.name.contains(query, true) || it.bundleId.contains(query, true)
                    }
                    PullToRefreshBox(
                        isRefreshing = vm.loading && vm.page == 0,
                        onRefresh = vm::reload,
                        modifier = Modifier.fillMaxSize(),
                    ) {
                        if (shown.isEmpty()) {
                            EmptyState(stringResource(R.string.library_no_match, query), Icons.Rounded.SearchOff)
                        } else {
                            LazyColumn(Modifier.fillMaxSize()) {
                                items(shown, key = { it.id }) { owned ->
                                    val detail = vm.details[owned.id]
                                    val bundle = owned.bundleId.ifBlank { detail?.bundleId.orEmpty() }
                                    val version = detail?.version ?: owned.version
                                    val downloadState = DownloadMatcher.stateFor(tasks, owned.id, bundle, version)
                                    AppRow(
                                        icon = detail?.icon,
                                        name = owned.name.ifBlank { detail?.trackName.orEmpty() },
                                        bundleId = bundle,
                                        version = version,
                                        meta = listOfNotNull(
                                            owned.purchaseDate?.let { stringResource(R.string.library_acquired_on, shortDate(it)) },
                                            if (detail == null && !vm.loading) stringResource(R.string.library_unavailable_region) else null,
                                        ).joinToString(" · "),
                                        onClick = { actions.openApp(owned.id, actions.graph.session.account.value?.country) },
                                        onDownload = {
                                            actions.download(
                                                owned.id, owned.bundleId, owned.name.ifBlank { detail?.trackName.orEmpty() },
                                                detail?.icon, version,
                                            )
                                        },
                                        downloadState = downloadState,
                                    )
                                }
                                item {
                                    when {
                                        vm.loading -> Box(Modifier.fillMaxWidth().height(96.dp), contentAlignment = Alignment.Center) {
                                            CenteredLoading()
                                        }
                                        !vm.exhausted && query.isEmpty() -> SoftButton(
                                            stringResource(R.string.library_load_more, vm.apps.size, vm.total),
                                            onClick = vm::more,
                                            modifier = Modifier.fillMaxWidth().padding(16.dp),
                                        )
                                        else -> Box(Modifier.height(24.dp))
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
