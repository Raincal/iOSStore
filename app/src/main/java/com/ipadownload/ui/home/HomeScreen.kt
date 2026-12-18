package com.ipadownload.ui.home

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.WarningAmber
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.viewmodel.compose.viewModel
import com.ipadownload.core.DownloadEligibility
import com.ipadownload.data.Countries
import com.ipadownload.ui.Actions
import com.ipadownload.ui.charts.ChartsContent
import com.ipadownload.ui.charts.ChartsViewModel
import com.ipadownload.ui.components.CountryChip
import com.ipadownload.ui.components.CountryPickerDialog
import com.ipadownload.ui.components.SearchablePageHeader
import com.ipadownload.ui.components.flagEmoji
import com.ipadownload.ui.search.SearchContent
import com.ipadownload.ui.search.SearchViewModel
import com.ipadownload.ui.theme.StatusColors

/** Discover tab: App Store charts with an expandable search bar in the top header. */
@Composable
fun HomeScreen(actions: Actions) {
    val search: SearchViewModel = viewModel()
    val charts: ChartsViewModel = viewModel()
    val country by actions.graph.settings.country.collectAsState()
    val account by actions.graph.session.account.collectAsState()
    val accountCountry = account?.country?.uppercase()
    val regionMismatch = DownloadEligibility.isRegionMismatch(accountCountry, country)
    val focus = LocalFocusManager.current
    val keyboard = LocalSoftwareKeyboardController.current
    var searchExpanded by rememberSaveable { mutableStateOf(false) }
    var pendingFocus by remember { mutableStateOf(false) }
    var picking by rememberSaveable { mutableStateOf(false) }
    val searching = searchExpanded || search.query.isNotEmpty() || search.searched

    fun openSearch() {
        searchExpanded = true
        pendingFocus = true
    }

    fun exitSearch() {
        search.reset()
        focus.clearFocus()
        keyboard?.hide()
        pendingFocus = false
        searchExpanded = false
    }

    fun submit() {
        if (search.query.isBlank()) return
        focus.clearFocus()
        keyboard?.hide()
        search.search()
    }

    BackHandler(enabled = searching) { exitSearch() }

    Column(Modifier.fillMaxSize()) {
        SearchablePageHeader(
            title = stringResource(R.string.discover_title),
            searching = searching,
            query = search.query,
            onQueryChange = { text ->
                if (text.isEmpty() && search.searched) {
                    search.reset()
                } else {
                    search.query = text
                }
            },
            placeholder = stringResource(R.string.search_placeholder),
            onStartSearch = ::openSearch,
            onCloseSearch = ::exitSearch,
            onClearQuery = { search.reset() },
            onSearch = ::submit,
            autoFocus = pendingFocus,
            onAutoFocusConsumed = { pendingFocus = false },
        ) {
            CountryChip(country, mismatch = regionMismatch) { picking = true }
        }
        if (regionMismatch && accountCountry != null) {
            Surface(
                shape = RoundedCornerShape(12.dp),
                color = StatusColors.danger.copy(alpha = 0.08f),
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(start = 16.dp, end = 16.dp, bottom = 6.dp),
            ) {
                Row(
                    Modifier.padding(start = 12.dp, end = 8.dp, top = 7.dp, bottom = 7.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Icon(
                        Icons.Rounded.WarningAmber,
                        contentDescription = null,
                        tint = StatusColors.danger,
                        modifier = Modifier.size(16.dp),
                    )
                    Spacer(Modifier.width(8.dp))
                    Text(
                        stringResource(
                            R.string.discover_region_banner,
                            "${flagEmoji(country)} ${Countries.name(country)}",
                            Countries.name(accountCountry),
                        ),
                        style = MaterialTheme.typography.bodySmall,
                        color = StatusColors.danger,
                        modifier = Modifier.weight(1f),
                    )
                    Spacer(Modifier.width(6.dp))
                    Box(
                        Modifier
                            .clip(CircleShape)
                            .background(MaterialTheme.colorScheme.primary.copy(alpha = 0.14f))
                            .clickable {
                                actions.graph.settings.setCountry(accountCountry, explicit = false)
                                if (search.searched) search.search()
                            }
                            .padding(horizontal = 10.dp, vertical = 4.dp),
                    ) {
                        Text(
                            stringResource(R.string.discover_region_switch_back),
                            color = MaterialTheme.colorScheme.onPrimaryContainer,
                            fontSize = 12.sp,
                            fontWeight = FontWeight.SemiBold,
                        )
                    }
                }
            }
        }
        Box(Modifier.weight(1f)) {
            if (searching) {
                SearchContent(search, actions, country) { term ->
                    search.query = term
                    submit()
                }
            } else {
                ChartsContent(charts, actions, country)
            }
        }
    }
    if (picking) {
        CountryPickerDialog(
            current = country,
            accountCountry = accountCountry,
            onDismiss = { picking = false },
        ) {
            actions.graph.settings.setCountry(it)
            picking = false
            if (search.searched) search.search()
        }
    }
}
