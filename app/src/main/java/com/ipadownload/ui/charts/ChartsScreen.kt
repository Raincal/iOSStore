package com.ipadownload.ui.charts

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import android.app.Application
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import com.ipadownload.ui.theme.SectionLabel
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Leaderboard
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.pulltorefresh.PullToRefreshBox
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.ipadownload.IpaApp
import com.ipadownload.core.DownloadEligibility
import com.ipadownload.data.ChartEntry
import com.ipadownload.data.ChartType
import com.ipadownload.data.Countries
import com.ipadownload.data.Device
import com.ipadownload.data.Genre
import com.ipadownload.data.Genres
import com.ipadownload.download.AppDownloadState
import com.ipadownload.download.DownloadMatcher
import com.ipadownload.download.formatBytes
import com.ipadownload.ui.Actions
import com.ipadownload.ui.components.AppRow
import com.ipadownload.ui.components.CenteredLoading
import com.ipadownload.ui.components.ChoiceChip
import com.ipadownload.ui.components.EmptyState
import com.ipadownload.ui.components.ErrorState
import com.ipadownload.ui.components.ListPadding
import com.ipadownload.ui.components.PillTabs
import com.ipadownload.ui.components.Segmented
import com.ipadownload.ui.theme.StatusColors
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

class ChartsViewModel(application: Application) : AndroidViewModel(application) {
    private val graph = (application as IpaApp).graph

    var device by mutableStateOf(Device.iPhone); private set
    var type by mutableStateOf(ChartType.TopFree); private set
    var genre by mutableStateOf(Genres.all); private set
    var entries by mutableStateOf<List<ChartEntry>>(emptyList()); private set
    var loading by mutableStateOf(false); private set
    /** A pull-to-refresh is running (the list stays visible). */
    var refreshing by mutableStateOf(false); private set
    var error by mutableStateOf<String?>(null); private set
    private var loadedKey: String? = null
    private var job: Job? = null

    fun select(device: Device = this.device, type: ChartType = this.type, genre: Genre = this.genre) {
        val normalizedType = if (type.device == device) type else ChartType.forDevice(device).first()
        this.device = device
        this.type = normalizedType
        this.genre = genre
        load(force = false)
    }

    fun load(force: Boolean, pull: Boolean = false) {
        val country = graph.settings.country.value
        val key = "$country/${type.feed}/${genre.id}"
        if (!force && key == loadedKey && entries.isNotEmpty()) return
        loadedKey = key
        job?.cancel()
        refreshing = pull && entries.isNotEmpty()
        loading = !refreshing
        error = null
        job = viewModelScope.launch {
            try {
                entries = graph.api.chartWithDetails(type, country, genre.id, refresh = force)
            } catch (e: Exception) {
                error = e.message ?: e.toString()
                entries = emptyList()
                loadedKey = null
            } finally {
                loading = false
                refreshing = false
            }
        }
    }
}

/** Charts body of the Discover tab: chart tabs, one filter row, the ranked list. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ChartsContent(vm: ChartsViewModel, actions: Actions, country: String) {
    var pickingGenre by remember { mutableStateOf(false) }
    val account by actions.graph.session.account.collectAsState()
    val tasks by actions.graph.downloads.tasks.collectAsState()
    val accountCountry = account?.country?.uppercase()
    LaunchedEffect(country) { vm.load(force = false) }

    Column(Modifier.fillMaxSize()) {
        PillTabs(ChartType.forDevice(vm.device), vm.type, { stringResource(it.titleRes) }, { vm.select(type = it) })
        Row(
            Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp, vertical = 8.dp),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Segmented(Device.entries, vm.device, { it.label }) { vm.select(device = it) }
            ChoiceChip(stringResource(vm.genre.nameRes), selected = vm.genre != Genres.all, onClick = { pickingGenre = true }, dropdown = true)
            Spacer(Modifier.weight(1f))
        }
        Box(Modifier.weight(1f)) {
            when {
                vm.loading -> CenteredLoading(stringResource(R.string.charts_loading, stringResource(vm.type.titleRes)))
                vm.error != null -> ErrorState(vm.error!!) { vm.load(force = true) }
                vm.entries.isEmpty() -> EmptyState(stringResource(R.string.charts_empty), Icons.Rounded.Leaderboard)
                else -> PullToRefreshBox(
                    isRefreshing = vm.refreshing,
                    onRefresh = { vm.load(force = true, pull = true) },
                    modifier = Modifier.fillMaxSize(),
                ) {
                    LazyColumn(Modifier.fillMaxSize(), contentPadding = ListPadding) {
                        items(vm.entries, key = { it.id }) { entry ->
                            val details = entry.details
                            val downloadState = DownloadMatcher.stateFor(
                                tasks = tasks,
                                appId = entry.id,
                                bundleId = details?.bundleId ?: entry.bundleId,
                                version = details?.version.orEmpty(),
                            )
                            ChartRow(entry, actions, country, accountCountry, downloadState)
                        }
                    }
                }
            }
        }
    }
    if (pickingGenre) {
        GenreSheet(vm.genre, onDismiss = { pickingGenre = false }) {
            vm.select(genre = it)
            pickingGenre = false
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
private fun GenreSheet(current: Genre, onDismiss: () -> Unit, onPick: (Genre) -> Unit) {
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        containerColor = MaterialTheme.colorScheme.surfaceContainer,
    ) {
        Column(
            Modifier
                .verticalScroll(rememberScrollState())
                .padding(start = 20.dp, end = 20.dp, bottom = 24.dp),
        ) {
            Text(stringResource(R.string.genre_picker_title), style = MaterialTheme.typography.titleLarge)
            Spacer(Modifier.height(14.dp))
            ChoiceChip(stringResource(Genres.all.nameRes), selected = current == Genres.all, onClick = { onPick(Genres.all) })
            listOf(R.string.genre_group_apps to Genres.top, R.string.genre_group_games to Genres.games).forEach { (title, genres) ->
                Text(
                    stringResource(title),
                    style = SectionLabel,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(top = 18.dp, bottom = 8.dp),
                )
                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    genres.forEach { genre -> ChoiceChip(stringResource(genre.nameRes), selected = current == genre, onClick = { onPick(genre) }) }
                }
            }
        }
    }
}

@Composable
private fun ChartRow(
    entry: ChartEntry,
    actions: Actions,
    country: String,
    accountCountry: String?,
    downloadState: AppDownloadState,
) {
    val details = entry.details
    val isPaid = entry.isPaid
    val price = entry.displayPrice
    val regionMismatch = DownloadEligibility.isRegionMismatch(accountCountry, country)
    val meta = listOfNotNull(
        details?.sizeBytes?.let(::formatBytes),
        details?.averageUserRating?.takeIf { it > 0 }?.let { "★%.1f".format(it) },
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
        icon = details?.icon ?: entry.icon,
        name = entry.name,
        bundleId = details?.bundleId ?: entry.bundleId,
        version = details?.version,
        meta = meta,
        leading = entry.rank.toString(),
        onClick = { actions.openApp(entry.id, country) },
        onDownload = {
            actions.download(
                id = entry.id,
                bundleId = details?.bundleId ?: entry.bundleId,
                name = entry.name,
                icon = details?.icon ?: entry.icon,
                version = details?.version.orEmpty(),
                appRegion = country,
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
