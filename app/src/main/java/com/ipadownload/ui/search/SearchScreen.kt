package com.ipadownload.ui.search

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import android.app.Application
import android.content.Context
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Badge
import androidx.compose.material.icons.rounded.Link
import androidx.compose.material.icons.rounded.Numbers
import androidx.compose.material.icons.rounded.Person
import androidx.compose.material.icons.rounded.SearchOff
import androidx.compose.material.icons.rounded.TextFields
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.ipadownload.IpaApp
import com.ipadownload.core.DownloadEligibility
import com.ipadownload.data.AppStoreApi
import com.ipadownload.data.Countries
import com.ipadownload.data.Device
import com.ipadownload.data.SearchAttribute
import com.ipadownload.data.StoreApp
import com.ipadownload.download.DownloadMatcher
import com.ipadownload.download.formatBytes
import com.ipadownload.ui.Actions
import com.ipadownload.ui.components.AppRow
import com.ipadownload.ui.components.CenteredLoading
import com.ipadownload.ui.components.ChoiceChip
import com.ipadownload.ui.components.EmptyState
import com.ipadownload.ui.components.ErrorState
import com.ipadownload.ui.components.IconBadge
import com.ipadownload.ui.components.ListPadding
import com.ipadownload.ui.components.Segmented
import com.ipadownload.ui.theme.SectionLabel
import com.ipadownload.ui.theme.StatusColors
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

enum class QueryKind(@androidx.annotation.StringRes val labelRes: Int) { Keyword(R.string.search_kind_keyword), AppId(R.string.search_kind_appid), Bundle(R.string.search_kind_bundle), Link(R.string.search_kind_link) }

class SearchViewModel(application: Application) : AndroidViewModel(application) {
    private val graph = (application as IpaApp).graph
    private val prefs = application.getSharedPreferences("search", Context.MODE_PRIVATE)

    var query by mutableStateOf("")
    var device by mutableStateOf(Device.iPhone)
    var attribute by mutableStateOf(SearchAttribute.Any)
    var loading by mutableStateOf(false); private set
    var error by mutableStateOf<String?>(null); private set
    var results by mutableStateOf<List<StoreApp>>(emptyList()); private set
    var resultCountry by mutableStateOf(graph.settings.country.value); private set
    var searched by mutableStateOf(false); private set
    var kind by mutableStateOf(QueryKind.Keyword); private set
    val history = mutableStateListOf<String>().apply {
        addAll(prefs.getString("history", "").orEmpty().split('\n').filter { it.isNotBlank() })
    }
    private var job: Job? = null

    fun classify(text: String): QueryKind {
        val term = text.trim()
        return when {
            AppStoreApi.appIdFromLink(term) != null -> QueryKind.Link
            term.isNotEmpty() && term.all(Char::isDigit) -> QueryKind.AppId
            term.contains('.') && !term.contains(' ') &&
                term.all { it.isLetterOrDigit() || it == '.' || it == '-' || it == '_' } -> QueryKind.Bundle
            else -> QueryKind.Keyword
        }
    }

    fun search() {
        val term = query.trim()
        if (term.isEmpty()) return
        remember(term)
        job?.cancel()
        loading = true
        error = null
        searched = true
        kind = classify(term)
        val country = graph.settings.country.value
        val effectiveCountry = if (kind == QueryKind.Link) AppStoreApi.countryFromLink(term) ?: country else country
        resultCountry = effectiveCountry
        job = viewModelScope.launch {
            try {
                results = when (kind) {
                    QueryKind.Link -> listOfNotNull(
                        graph.api.lookup(AppStoreApi.appIdFromLink(term)!!, effectiveCountry)
                    )
                    QueryKind.AppId -> listOfNotNull(graph.api.lookup(term.toLong(), country))
                    QueryKind.Bundle -> listOfNotNull(graph.api.lookupBundle(term, country))
                        .ifEmpty { graph.api.search(term, country, device, attribute) }
                    QueryKind.Keyword -> graph.api.search(term, country, device, attribute, limit = 100)
                }
            } catch (e: Exception) {
                error = e.message ?: e.toString()
                results = emptyList()
            } finally {
                loading = false
            }
        }
    }

    /** Leave search mode: back to the charts. */
    fun reset() {
        job?.cancel()
        query = ""
        searched = false
        loading = false
        error = null
        results = emptyList()
    }

    private fun remember(term: String) {
        history.remove(term)
        history.add(0, term)
        while (history.size > 12) history.removeAt(history.lastIndex)
        prefs.edit().putString("history", history.joinToString("\n")).apply()
    }

    fun clearHistory() {
        history.clear()
        prefs.edit().remove("history").apply()
    }
}

/** Search mode body: recent searches before the first search, results after it. */
@Composable
fun SearchContent(vm: SearchViewModel, actions: Actions, country: String, onPick: (String) -> Unit) {
    when {
        !vm.searched -> SearchHome(vm, onPick)
        vm.loading -> CenteredLoading(stringResource(R.string.search_searching))
        vm.error != null -> ErrorState(vm.error!!, vm::search)
        else -> Column(Modifier.fillMaxSize()) {
            if (vm.kind == QueryKind.Keyword) {
                Row(
                    Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 16.dp, vertical = 6.dp),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Segmented(Device.entries, vm.device, { it.label }) { vm.device = it; vm.search() }
                    Segmented(SearchAttribute.entries, vm.attribute, { stringResource(if (it == SearchAttribute.Any) R.string.search_by_name else R.string.search_by_developer) }) {
                        vm.attribute = it; vm.search()
                    }
                }
            }
            if (vm.results.isEmpty()) {
                EmptyState(
                    stringResource(R.string.search_empty, vm.query.trim(), Countries.name(country)),
                    Icons.Rounded.SearchOff,
                    title = stringResource(R.string.search_empty_title),
                )
            } else {
                LazyColumn(contentPadding = ListPadding) {
                    item {
                        Text(
                            stringResource(R.string.search_found, vm.results.size, stringResource(vm.kind.labelRes)),
                            style = SectionLabel,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            modifier = Modifier.padding(horizontal = 20.dp, vertical = 6.dp),
                        )
                    }
                    items(vm.results, key = { it.trackId }) { app ->
                        StoreAppRow(app, actions, appRegion = vm.resultCountry)
                    }
                }
            }
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun SearchHome(vm: SearchViewModel, onPick: (String) -> Unit) {
    LazyColumn(Modifier.fillMaxSize(), contentPadding = ListPadding) {
        val typed = vm.query.trim()
        if (typed.isNotEmpty()) {
            item {
                val kind = vm.classify(typed)
                Text(
                    stringResource(R.string.search_hint_enter, stringResource(kind.labelRes)),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
                )
            }
        }
        if (vm.history.isNotEmpty()) {
            item {
                Row(Modifier.padding(start = 20.dp, end = 8.dp, top = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                    Text(stringResource(R.string.search_recent), style = MaterialTheme.typography.titleSmall, modifier = Modifier.weight(1f))
                    TextButton(onClick = vm::clearHistory) { Text(stringResource(R.string.search_clear), color = MaterialTheme.colorScheme.onSurfaceVariant) }
                }
                FlowRow(
                    Modifier.padding(horizontal = 16.dp),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    vm.history.forEach { term -> ChoiceChip(term, onClick = { onPick(term) }) }
                }
                Spacer(Modifier.height(20.dp))
            }
        }
        item {
            Text(
                stringResource(R.string.search_try_header),
                style = MaterialTheme.typography.titleSmall,
                modifier = Modifier.padding(start = 20.dp, top = 8.dp, bottom = 4.dp),
            )
        }
        item { Hint(Icons.Rounded.TextFields, stringResource(R.string.search_tip_name_title), stringResource(R.string.search_tip_name_example)) { onPick("Notion") } }
        item { Hint(Icons.Rounded.Person, stringResource(R.string.search_tip_dev_title), stringResource(R.string.search_tip_dev_example), null) }
        item { Hint(Icons.Rounded.Numbers, stringResource(R.string.search_tip_appid_title), stringResource(R.string.search_tip_appid_example)) { onPick("414478124") } }
        item { Hint(Icons.Rounded.Badge, stringResource(R.string.search_tip_bundle_title), stringResource(R.string.search_tip_bundle_example)) { onPick("com.tencent.xin") } }
        item { Hint(Icons.Rounded.Link, stringResource(R.string.search_tip_link_title), stringResource(R.string.search_tip_link_example), null) }
    }
}

@Composable
private fun Hint(icon: ImageVector, title: String, example: String, onTry: (() -> Unit)?) {
    Row(
        Modifier
            .fillMaxWidth()
            .then(if (onTry != null) Modifier.clickable(onClick = onTry) else Modifier)
            .padding(horizontal = 20.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        IconBadge(icon)
        Spacer(Modifier.width(12.dp))
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyMedium)
            Text(example, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.outline)
        }
        if (onTry != null) {
            Text(stringResource(R.string.search_try), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.primary)
        }
    }
}

@Composable
fun StoreAppRow(
    app: StoreApp,
    actions: Actions,
    appRegion: String? = null,
    leading: String? = null,
) {
    val browsingCountry by actions.graph.settings.country.collectAsState()
    val account by actions.graph.session.account.collectAsState()
    val tasks by actions.graph.downloads.tasks.collectAsState()
    val accountCountry = account?.country?.uppercase()
    val resolvedRegion = (appRegion ?: browsingCountry).uppercase()
    val downloadState = DownloadMatcher.stateFor(
        tasks = tasks,
        appId = app.trackId,
        bundleId = app.bundleId,
        version = app.version,
    )
    val regionMismatch = DownloadEligibility.isRegionMismatch(accountCountry, resolvedRegion)
    val isPaid = !app.isFree
    val price = app.priceLabel.takeIf { isPaid && it.isNotBlank() }
    val meta = listOfNotNull(
        app.sizeBytes?.let(::formatBytes),
        app.averageUserRating?.takeIf { it > 0 }?.let { "★%.1f".format(it) },
        price,
    ).joinToString(" · ")
    val notice = when {
        regionMismatch && isPaid && !price.isNullOrBlank() ->
            stringResource(R.string.app_item_wrong_region_paid, price)
        regionMismatch && accountCountry != null ->
            stringResource(R.string.app_item_wrong_region, Countries.name(accountCountry))
        isPaid ->
            stringResource(R.string.app_item_paid_notice)
        else -> null
    }
    val noticeColor = if (regionMismatch) StatusColors.danger else StatusColors.warning
    val actionLabel = when {
        regionMismatch -> stringResource(R.string.app_item_wrong_region_btn)
        isPaid -> price ?: stringResource(R.string.app_item_paid_btn)
        else -> null
    }
    val actionColor = when {
        regionMismatch -> StatusColors.danger
        isPaid -> StatusColors.warning
        else -> MaterialTheme.colorScheme.primary
    }
    AppRow(
        icon = app.icon,
        name = app.trackName,
        bundleId = app.bundleId,
        version = app.version,
        meta = meta,
        leading = leading,
        onClick = { actions.openApp(app.trackId, resolvedRegion) },
        onDownload = {
            actions.download(
                id = app.trackId,
                bundleId = app.bundleId,
                name = app.trackName,
                icon = app.icon,
                version = app.version,
                appRegion = resolvedRegion,
                isPaid = isPaid,
                priceLabel = price,
            )
        },
        actionLabel = actionLabel,
        actionColor = actionColor,
        notice = notice,
        noticeColor = noticeColor,
        downloadState = downloadState,
    )
}
