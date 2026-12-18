package com.ipadownload.ui.detail

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import android.app.Application
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Apps
import androidx.compose.material.icons.rounded.RateReview
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import androidx.lifecycle.viewmodel.compose.viewModel
import com.ipadownload.IpaApp
import com.ipadownload.data.Countries
import com.ipadownload.data.Review
import com.ipadownload.data.ReviewSort
import com.ipadownload.data.StoreApp
import com.ipadownload.ui.Actions
import com.ipadownload.ui.components.CenteredLoading
import com.ipadownload.ui.components.CountryChip
import com.ipadownload.ui.components.CountryPickerDialog
import com.ipadownload.ui.components.EmptyState
import com.ipadownload.ui.components.ErrorState
import com.ipadownload.ui.components.RatingStars
import com.ipadownload.ui.components.SectionCard
import com.ipadownload.ui.components.Segmented
import com.ipadownload.ui.components.SoftButton
import com.ipadownload.ui.components.TopBar
import com.ipadownload.ui.components.shortDate
import com.ipadownload.ui.search.StoreAppRow
import com.ipadownload.ui.theme.SectionLabel
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

class ReviewsViewModel(application: Application) : AndroidViewModel(application) {
    private val graph = (application as IpaApp).graph

    var sort by mutableStateOf(ReviewSort.Recent); private set
    var reviews by mutableStateOf<List<Review>>(emptyList()); private set
    var page by mutableStateOf(0); private set
    var loading by mutableStateOf(false); private set
    var exhausted by mutableStateOf(false); private set
    var error by mutableStateOf<String?>(null); private set
    var country by mutableStateOf(graph.settings.country.value); private set
    private var appId = 0L
    private var job: Job? = null

    fun start(appId: Long) {
        if (this.appId == appId) return
        this.appId = appId
        reload()
    }

    fun changeSort(value: ReviewSort) { sort = value; reload() }
    fun changeCountry(value: String) { country = value; reload() }

    fun reload() {
        job?.cancel()
        reviews = emptyList()
        page = 0
        exhausted = false
        more()
    }

    fun more() {
        if (loading || exhausted) return
        loading = true
        error = null
        job = viewModelScope.launch {
            try {
                val next = page + 1
                val items = graph.api.reviews(appId, country, next, sort)
                reviews = (reviews + items).distinctBy { it.id }
                page = next
                exhausted = items.isEmpty() || next >= 10
            } catch (e: Exception) {
                error = e.message ?: e.toString()
            } finally {
                loading = false
            }
        }
    }
}

@Composable
fun ReviewsScreen(actions: Actions, appId: Long, name: String) {
    val vm: ReviewsViewModel = viewModel(key = "reviews-$appId")
    var picking by remember { mutableStateOf(false) }
    LaunchedEffect(appId) { vm.start(appId) }
    Column(Modifier.fillMaxSize()) {
        TopBar(title = stringResource(R.string.reviews_title), subtitle = name, onBack = { actions.nav.popBackStack() })
        LazyColumn {
            item {
                Row(
                    Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 16.dp, vertical = 6.dp),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Segmented(ReviewSort.entries, vm.sort, { stringResource(it.labelRes) }) { vm.changeSort(it) }
                    CountryChip(vm.country) { picking = true }
                }
            }
            items(vm.reviews, key = { it.id }) { review -> ReviewCard(review) }
            item {
                when {
                    vm.loading -> Box(Modifier.fillMaxWidth().height(120.dp)) { CenteredLoading() }
                    vm.error != null -> Box(Modifier.fillMaxWidth().height(320.dp)) { ErrorState(vm.error!!, vm::more) }
                    vm.reviews.isEmpty() -> Box(Modifier.fillMaxWidth().height(320.dp)) {
                        EmptyState(stringResource(R.string.reviews_empty, Countries.name(vm.country)), Icons.Rounded.RateReview)
                    }
                    !vm.exhausted -> SoftButton(
                        stringResource(R.string.reviews_load_more),
                        onClick = vm::more,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(16.dp),
                    )
                    else -> Text(
                        stringResource(R.string.reviews_all_shown, vm.reviews.size),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.outline,
                        textAlign = TextAlign.Center,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(20.dp),
                    )
                }
            }
        }
    }
    if (picking) {
        CountryPickerDialog(vm.country, onDismiss = { picking = false }) { vm.changeCountry(it); picking = false }
    }
}

@Composable
private fun ReviewCard(review: Review) {
    SectionCard {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                review.title,
                style = MaterialTheme.typography.titleSmall,
                modifier = Modifier.weight(1f),
                maxLines = 2,
                overflow = TextOverflow.Ellipsis,
            )
            RatingStars(review.rating.toDouble())
        }
        Spacer(Modifier.height(2.dp))
        Text(
            "${review.author} · v${review.version} · ${shortDate(review.updated)}" + if (review.votes > 0) " · " + stringResource(R.string.reviews_helpful, review.votes) else "",
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.outline,
        )
        Spacer(Modifier.height(8.dp))
        ExpandableText(review.content, collapsedLines = 6)
    }
}

class DeveloperViewModel(application: Application) : AndroidViewModel(application) {
    private val graph = (application as IpaApp).graph
    var apps by mutableStateOf<List<StoreApp>>(emptyList()); private set
    var loading by mutableStateOf(false); private set
    var error by mutableStateOf<String?>(null); private set
    private var loaded = 0L

    fun load(artistId: Long, force: Boolean = false) {
        if (!force && loaded == artistId) return
        loaded = artistId
        loading = true
        error = null
        viewModelScope.launch {
            try {
                apps = graph.api.developerApps(artistId, graph.settings.country.value)
            } catch (e: Exception) {
                error = e.message ?: e.toString()
            } finally {
                loading = false
            }
        }
    }
}

@Composable
fun DeveloperScreen(actions: Actions, artistId: Long, name: String) {
    val vm: DeveloperViewModel = viewModel(key = "developer-$artistId")
    val country by actions.graph.settings.country.collectAsState()
    LaunchedEffect(artistId, country) { vm.load(artistId, force = true) }
    Column(Modifier.fillMaxSize()) {
        TopBar(
            title = name.ifBlank { stringResource(R.string.developer_title) },
            subtitle = stringResource(R.string.developer_subtitle, Countries.name(country)),
            onBack = { actions.nav.popBackStack() },
        )
        when {
            vm.loading -> CenteredLoading()
            vm.error != null -> ErrorState(vm.error!!) { vm.load(artistId, force = true) }
            vm.apps.isEmpty() -> EmptyState(stringResource(R.string.developer_empty), Icons.Rounded.Apps)
            else -> LazyColumn {
                item {
                    Text(
                        stringResource(R.string.developer_count, vm.apps.size),
                        style = SectionLabel,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
                    )
                }
                items(vm.apps, key = { it.trackId }) { StoreAppRow(it, actions, appRegion = country) }
                item { Spacer(Modifier.height(24.dp)) }
            }
        }
    }
}
