package com.ipadownload.ui.detail

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import android.app.Application
import android.content.Intent
import android.net.Uri
import androidx.compose.animation.animateContentSize
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.OpenInNew
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.ContentCopy
import androidx.compose.material.icons.rounded.Download
import androidx.compose.material.icons.rounded.History
import androidx.compose.material.icons.rounded.RateReview
import androidx.compose.material.icons.rounded.Share
import androidx.compose.material.icons.rounded.Star
import androidx.compose.material.icons.rounded.Verified
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import androidx.lifecycle.viewmodel.compose.viewModel
import coil.compose.AsyncImagePainter
import coil.compose.rememberAsyncImagePainter
import com.ipadownload.IpaApp
import com.ipadownload.core.DownloadEligibility
import com.ipadownload.core.EngineException
import com.ipadownload.core.ErrorFormatter
import com.ipadownload.data.Countries
import com.ipadownload.data.StoreApp
import com.ipadownload.download.AppDownloadState
import com.ipadownload.download.DownloadMatcher
import com.ipadownload.download.formatBytes
import com.ipadownload.ui.Actions
import com.ipadownload.ui.Routes
import com.ipadownload.ui.components.AppIcon
import com.ipadownload.ui.components.CenteredLoading
import com.ipadownload.ui.components.ErrorState
import com.ipadownload.ui.components.InfoRow
import com.ipadownload.ui.components.PrimaryButton
import com.ipadownload.ui.components.SectionCard
import com.ipadownload.ui.components.SoftButton
import com.ipadownload.ui.components.TopBar
import com.ipadownload.ui.components.copyText
import com.ipadownload.ui.components.flagEmoji
import com.ipadownload.ui.components.formatCount
import com.ipadownload.ui.components.shortDate
import com.ipadownload.ui.components.toast
import com.ipadownload.ui.search.StoreAppRow
import com.ipadownload.ui.theme.StatusColors
import kotlinx.coroutines.launch

class AppDetailViewModel(application: Application) : AndroidViewModel(application) {
    private val graph = (application as IpaApp).graph

    var app by mutableStateOf<StoreApp?>(null); private set
    var country by mutableStateOf(""); private set
    var unavailableInAccountRegion by mutableStateOf<String?>(null); private set
    var loading by mutableStateOf(false); private set
    var error by mutableStateOf<String?>(null); private set
    var related by mutableStateOf<List<StoreApp>>(emptyList()); private set
    var licensing by mutableStateOf(false); private set
    private var loadedId: Long? = null

    fun load(id: Long, requestedCountry: String?, force: Boolean = false) {
        if (!force && loadedId == id) return
        loadedId = id
        loading = true
        error = null
        unavailableInAccountRegion = null
        viewModelScope.launch {
            try {
                // Try the requested region, then the browsing and account regions, then US/CN.
                val candidates = listOfNotNull(
                    requestedCountry,
                    graph.settings.country.value,
                    graph.session.account.value?.country,
                    "US",
                    "CN",
                ).map { it.uppercase() }.distinct()
                var found: StoreApp? = null
                for (candidate in candidates) {
                    found = graph.api.lookup(id, candidate)
                    if (found != null) {
                        country = candidate
                        break
                    }
                }
                app = found
                if (found == null) error = getApplication<android.app.Application>().getString(R.string.detail_not_found, id.toString(), candidates.joinToString("/"))
                val accountCountry = graph.session.account.value?.country?.uppercase()
                if (found != null && accountCountry != null && !country.equals(accountCountry, ignoreCase = true)) {
                    val inAccountRegion = runCatching { graph.api.lookup(id, accountCountry) }.getOrNull()
                    if (inAccountRegion == null) unavailableInAccountRegion = accountCountry
                }
                found?.artistId?.let { artist ->
                    related = runCatching { graph.api.developerApps(artist, country) }.getOrDefault(emptyList())
                        .filter { it.trackId != id }
                }
            } catch (e: Exception) {
                error = e.message ?: e.toString()
            } finally {
                loading = false
            }
        }
    }

    fun acquireLicense(onResult: (String) -> Unit, onLogin: () -> Unit) {
        val target = app ?: return
        if (graph.session.account.value == null) {
            onLogin()
            return
        }
        licensing = true
        viewModelScope.launch {
            try {
                val owned = graph.engine.purchase(target.trackId, target.bundleId)
                val app = getApplication<android.app.Application>()
                onResult(if (owned) app.getString(R.string.license_owned) else app.getString(R.string.license_acquired))
            } catch (e: EngineException) {
                val formatted = ErrorFormatter.format(getApplication(), e, graph.session.account.value?.country)
                onResult(formatted.summary)
            } finally {
                licensing = false
            }
        }
    }
}

@Composable
fun AppDetailScreen(actions: Actions, id: Long, country: String?) {
    val vm: AppDetailViewModel = viewModel(key = "detail-$id")
    val context = LocalContext.current
    val browsingCountry by actions.graph.settings.country.collectAsState()
    var initialCountry by remember(id) { mutableStateOf(country) }
    var lastBrowsing by remember(id) { mutableStateOf(browsingCountry) }
    LaunchedEffect(id, browsingCountry) {
        val switched = !browsingCountry.equals(lastBrowsing, ignoreCase = true)
        lastBrowsing = browsingCountry
        if (switched) initialCountry = null
        vm.load(id, initialCountry, force = switched)
    }
    val app = vm.app
    val shots = app?.let { it.screenshotUrls.ifEmpty { it.ipadScreenshotUrls } }.orEmpty()
    var previewIndex by remember(id) { mutableStateOf<Int?>(null) }
    Box(Modifier.fillMaxSize()) {
        Column(Modifier.fillMaxSize()) {
        TopBar(
            title = "",
            onBack = { actions.nav.popBackStack() },
            actions = {
                app?.trackViewUrl?.let { url ->
                    IconButton(onClick = {
                        context.startActivity(
                            Intent.createChooser(Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_TEXT, url), null)
                        )
                    }) { Icon(Icons.Rounded.Share, stringResource(R.string.action_share), tint = MaterialTheme.colorScheme.onSurfaceVariant) }
                }
            },
        )
        when {
            vm.loading && app == null -> CenteredLoading()
            app == null -> ErrorState(vm.error ?: stringResource(R.string.detail_load_failed)) { vm.load(id, country, force = true) }
            else -> LazyColumn(contentPadding = PaddingValues(bottom = 32.dp)) {
                item { Header(app, actions) }
                item { Stats(app) }
                item { ActionBar(app, vm, actions) }
                if (shots.isNotEmpty()) {
                    item {
                        SectionTitle(stringResource(if (app.screenshotUrls.isEmpty()) R.string.detail_preview_ipad else R.string.detail_preview))
                        LazyRow(
                            contentPadding = PaddingValues(horizontal = 20.dp),
                            horizontalArrangement = Arrangement.spacedBy(10.dp),
                        ) {
                            itemsIndexed(shots) { index, url ->
                                Screenshot(
                                    url = url,
                                    contentDescription = stringResource(R.string.detail_screenshot_desc, index + 1, shots.size),
                                    onClick = { previewIndex = index },
                                )
                            }
                        }
                    }
                }
                if (!app.releaseNotes.isNullOrBlank()) {
                    item {
                        SectionTitle(stringResource(R.string.detail_whats_new), trailing = "v${app.version} · ${shortDate(app.currentVersionReleaseDate)}")
                        SectionCard { ExpandableText(app.releaseNotes, collapsedLines = 4) }
                    }
                }
                if (!app.description.isNullOrBlank()) {
                    item {
                        SectionTitle(stringResource(R.string.detail_description))
                        SectionCard { ExpandableText(app.description) }
                    }
                }
                item { Information(app, vm.country) }
                if (vm.related.isNotEmpty()) {
                    item {
                        Row(
                            Modifier
                                .fillMaxWidth()
                                .padding(start = 20.dp, end = 8.dp, top = 18.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Text(
                                stringResource(R.string.detail_other_apps, app.artistName),
                                style = MaterialTheme.typography.titleMedium,
                                modifier = Modifier.weight(1f),
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                            TextButton(onClick = {
                                app.artistId?.let { actions.nav.navigate(Routes.developer(it, app.artistName)) }
                            }) { Text(stringResource(R.string.detail_see_all, vm.related.size + 1)) }
                        }
                    }
                    items(vm.related.take(5), key = { it.trackId }) { StoreAppRow(it, actions, appRegion = vm.country) }
                }
            }
        }
        }
        previewIndex?.let { index ->
            if (shots.isNotEmpty()) {
                ScreenshotViewerOverlay(
                    urls = shots,
                    initialIndex = index,
                    onDismiss = { previewIndex = null },
                )
            }
        }
    }
}

/** A store screenshot at its own aspect ratio (Apple serves them fitted into a bounding box). */
@Composable
private fun Screenshot(url: String, contentDescription: String, onClick: () -> Unit) {
    val painter = rememberAsyncImagePainter(url)
    val size = (painter.state as? AsyncImagePainter.State.Success)?.painter?.intrinsicSize
    val ratio = size?.takeIf { it.width > 0f && it.height > 0f }?.let { it.width / it.height } ?: (9f / 16f)
    val shape = RoundedCornerShape(18.dp)
    Image(
        painter = painter,
        contentDescription = contentDescription,
        contentScale = ContentScale.Fit,
        modifier = Modifier
            .height(if (ratio > 1f) 220.dp else 380.dp)
            .aspectRatio(ratio)
            .clip(shape)
            .background(MaterialTheme.colorScheme.surfaceVariant)
            .border(0.75.dp, MaterialTheme.colorScheme.outlineVariant, shape)
            .clickable(onClick = onClick),
    )
}

@Composable
private fun SectionTitle(text: String, trailing: String? = null) {
    Row(
        Modifier
            .fillMaxWidth()
            .padding(start = 20.dp, end = 20.dp, top = 20.dp, bottom = 4.dp),
        verticalAlignment = Alignment.Bottom,
    ) {
        Text(text, style = MaterialTheme.typography.titleMedium, modifier = Modifier.weight(1f))
        if (trailing != null) {
            Text(trailing, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

@Composable
private fun Header(app: StoreApp, actions: Actions) {
    val context = LocalContext.current
    Row(Modifier.padding(start = 20.dp, end = 20.dp, top = 4.dp, bottom = 16.dp), verticalAlignment = Alignment.CenterVertically) {
        AppIcon(app.icon, 104.dp)
        Spacer(Modifier.width(16.dp))
        Column(Modifier.weight(1f)) {
            Text(app.trackName, style = MaterialTheme.typography.titleLarge, maxLines = 2, overflow = TextOverflow.Ellipsis)
            Spacer(Modifier.height(2.dp))
            Text(
                app.artistName,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.primary,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.clickable {
                    app.artistId?.let { actions.nav.navigate(Routes.developer(it, app.artistName)) }
                },
            )
            Spacer(Modifier.height(6.dp))
            Row(
                Modifier
                    .clip(RoundedCornerShape(8.dp))
                    .background(MaterialTheme.colorScheme.surfaceVariant)
                    .clickable { context.copyText(context.getString(R.string.info_bundle), app.bundleId) }
                    .padding(horizontal = 8.dp, vertical = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    app.bundleId,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    modifier = Modifier.weight(1f, fill = false),
                )
                Spacer(Modifier.width(4.dp))
                Icon(Icons.Rounded.ContentCopy, stringResource(R.string.detail_copy_bundle), tint = MaterialTheme.colorScheme.outline, modifier = Modifier.size(12.dp))
            }
        }
    }
}

@Composable
private fun Stats(app: StoreApp) {
    Row(
        Modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp)
            .clip(MaterialTheme.shapes.large)
            .background(MaterialTheme.colorScheme.surfaceContainer)
            .padding(vertical = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        StatCell(stringResource(R.string.stat_rating), "%.1f".format(app.averageUserRating ?: 0.0), star = true, sub = stringResource(R.string.stat_count_ratings, formatCount(app.userRatingCount)))
        StatDivider()
        StatCell(stringResource(R.string.stat_size), app.sizeBytes?.let(::formatBytes) ?: "—")
        StatDivider()
        StatCell(stringResource(R.string.stat_version), app.version.ifBlank { "—" })
        StatDivider()
        StatCell(stringResource(R.string.stat_age), app.trackContentRating ?: app.contentAdvisoryRating ?: "—")
    }
}

@Composable
private fun androidx.compose.foundation.layout.RowScope.StatCell(label: String, value: String, star: Boolean = false, sub: String? = null) {
    Column(Modifier.weight(1f).padding(horizontal = 4.dp), horizontalAlignment = Alignment.CenterHorizontally) {
        Text(label, style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.outline, maxLines = 1, overflow = TextOverflow.Ellipsis)
        Spacer(Modifier.height(4.dp))
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                value,
                style = MaterialTheme.typography.titleMedium,
                color = MaterialTheme.colorScheme.onSurface,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                textAlign = TextAlign.Center,
            )
            if (star) {
                Spacer(Modifier.width(2.dp))
                Icon(Icons.Rounded.Star, null, tint = StatusColors.star, modifier = Modifier.size(15.dp))
            }
        }
        if (sub != null) {
            Text(sub, style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.outline, maxLines = 1)
        }
    }
}

@Composable
private fun StatDivider() {
    Box(
        Modifier
            .width(1.dp)
            .height(28.dp)
            .background(MaterialTheme.colorScheme.outlineVariant),
    )
}

@Composable
private fun ActionBar(app: StoreApp, vm: AppDetailViewModel, actions: Actions) {
    val context = LocalContext.current
    val account by actions.graph.session.account.collectAsState()
    val tasks by actions.graph.downloads.tasks.collectAsState()
    val accountCountry = account?.country?.uppercase()
    val regionMismatch = vm.unavailableInAccountRegion != null ||
        DownloadEligibility.isRegionMismatch(accountCountry, vm.country)
    val isPaid = !app.isFree
    val downloadState = DownloadMatcher.stateFor(tasks, app.trackId, app.bundleId, app.version)
    Column(Modifier.padding(start = 16.dp, end = 16.dp, top = 14.dp)) {
        val downloadLabel = when {
            regionMismatch -> stringResource(R.string.detail_download_wrong_region)
            isPaid && app.priceLabel.isNotBlank() -> stringResource(R.string.detail_download_paid, app.priceLabel)
            else -> stringResource(R.string.detail_download_latest)
        }
        val onDownloadClick = {
            actions.download(
                id = app.trackId,
                bundleId = app.bundleId,
                name = app.trackName,
                icon = app.icon,
                version = app.version,
                appRegion = vm.country.takeIf { it.isNotBlank() },
                isPaid = isPaid,
                priceLabel = app.priceLabel.takeIf { isPaid && it.isNotBlank() },
            )
        }
        when (downloadState) {
            is AppDownloadState.Queued -> {
                PrimaryButton(
                    stringResource(R.string.detail_btn_queued),
                    onClick = onDownloadClick,
                    loading = true,
                )
                Spacer(Modifier.height(8.dp))
                LinearProgressIndicator(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(4.dp)
                        .clip(CircleShape),
                    trackColor = MaterialTheme.colorScheme.surfaceVariant,
                    gapSize = 0.dp,
                )
            }
            is AppDownloadState.Downloading -> {
                val activeLabel = when {
                    downloadState.decrypting -> stringResource(R.string.detail_btn_decrypting)
                    downloadState.percent != null -> stringResource(R.string.detail_btn_downloading_pct, downloadState.percent)
                    else -> stringResource(R.string.detail_btn_downloading)
                }
                PrimaryButton(
                    activeLabel,
                    onClick = onDownloadClick,
                    loading = true,
                )
                Spacer(Modifier.height(8.dp))
                val barModifier = Modifier
                    .fillMaxWidth()
                    .height(4.dp)
                    .clip(CircleShape)
                val progress = downloadState.task.progress
                if (progress != null && !downloadState.decrypting) {
                    LinearProgressIndicator(
                        progress = { progress },
                        modifier = barModifier,
                        trackColor = MaterialTheme.colorScheme.surfaceVariant,
                        gapSize = 0.dp,
                        drawStopIndicator = {},
                    )
                } else {
                    LinearProgressIndicator(
                        modifier = barModifier,
                        trackColor = MaterialTheme.colorScheme.surfaceVariant,
                        gapSize = 0.dp,
                    )
                }
            }
            is AppDownloadState.Downloaded -> {
                val ver = downloadState.task.version.ifBlank { app.version }.trim()
                val label = if (ver.isNotEmpty()) {
                    stringResource(R.string.detail_btn_downloaded, ver)
                } else {
                    stringResource(R.string.detail_btn_downloaded_plain)
                }
                SoftButton(
                    label,
                    onClick = onDownloadClick,
                    icon = Icons.Rounded.CheckCircle,
                    color = StatusColors.success,
                    height = 52.dp,
                    modifier = Modifier.fillMaxWidth(),
                )
                Spacer(Modifier.height(8.dp))
                Surface(
                    shape = MaterialTheme.shapes.small,
                    color = StatusColors.success.copy(alpha = 0.10f),
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(MaterialTheme.shapes.small)
                        .clickable { actions.openTab(Routes.Downloads) },
                ) {
                    Text(
                        stringResource(R.string.detail_downloaded_hint),
                        style = MaterialTheme.typography.bodySmall,
                        color = StatusColors.success,
                        modifier = Modifier.padding(horizontal = 12.dp, vertical = 8.dp),
                    )
                }
            }
            AppDownloadState.Idle -> {
                when {
                    regionMismatch -> SoftButton(
                        downloadLabel,
                        onClick = onDownloadClick,
                        icon = Icons.Rounded.Download,
                        color = StatusColors.danger,
                        height = 52.dp,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    isPaid -> SoftButton(
                        downloadLabel,
                        onClick = onDownloadClick,
                        icon = Icons.Rounded.Download,
                        color = StatusColors.warning,
                        height = 52.dp,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    else -> PrimaryButton(
                        downloadLabel,
                        onClick = onDownloadClick,
                        icon = Icons.Rounded.Download,
                    )
                }
            }
        }
        val regionNotice = when {
            vm.unavailableInAccountRegion != null ->
                stringResource(R.string.detail_region_notice, Countries.name(vm.unavailableInAccountRegion!!))
            regionMismatch && accountCountry != null ->
                stringResource(
                    R.string.detail_region_mismatch_notice,
                    "${flagEmoji(vm.country)} ${Countries.name(vm.country)}",
                    "${flagEmoji(accountCountry)} ${Countries.name(accountCountry)}",
                )
            else -> null
        }
        val paidNotice = if (isPaid && app.priceLabel.isNotBlank()) {
            stringResource(R.string.detail_paid_notice, app.priceLabel)
        } else {
            null
        }
        val notice = if (downloadState is AppDownloadState.Idle) regionNotice ?: paidNotice else null
        val noticeTint = if (regionNotice != null) StatusColors.danger else StatusColors.warning
        if (notice != null) {
            Spacer(Modifier.height(10.dp))
            Surface(
                shape = MaterialTheme.shapes.small,
                color = noticeTint.copy(alpha = 0.10f),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text(
                    notice,
                    style = MaterialTheme.typography.bodySmall,
                    color = noticeTint,
                    modifier = Modifier.padding(horizontal = 12.dp, vertical = 8.dp),
                )
            }
        }
        Spacer(Modifier.height(10.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            SoftButton(
                stringResource(R.string.detail_versions),
                onClick = { actions.nav.navigate(Routes.versions(app.trackId, app.bundleId, app.trackName, app.icon)) },
                icon = Icons.Rounded.History,
                modifier = Modifier.weight(1f),
            )
            SoftButton(
                stringResource(R.string.detail_reviews),
                onClick = { actions.nav.navigate(Routes.reviews(app.trackId, app.trackName)) },
                icon = Icons.Rounded.RateReview,
                modifier = Modifier.weight(1f),
            )
            if (app.isFree && !regionMismatch) {
                SoftButton(
                    if (vm.licensing) stringResource(R.string.detail_getting_license) else stringResource(R.string.detail_get_license),
                    onClick = { vm.acquireLicense({ context.toast(it) }, actions.requestLogin) },
                    icon = Icons.Rounded.Verified,
                    enabled = !vm.licensing,
                    modifier = Modifier.weight(1f),
                )
            }
        }
    }
}

@Composable
private fun Information(app: StoreApp, country: String) {
    val context = LocalContext.current
    SectionTitle(stringResource(R.string.detail_information))
    SectionCard {
        InfoRow("App ID", app.trackId.toString()) { context.copyText("App ID", app.trackId.toString()) }
        InfoRow(stringResource(R.string.info_bundle), app.bundleId) { context.copyText(context.getString(R.string.info_bundle), app.bundleId) }
        InfoRow(stringResource(R.string.info_developer), app.artistName)
        app.sellerName?.takeIf { it != app.artistName }?.let { InfoRow(stringResource(R.string.info_seller), it) }
        InfoRow(stringResource(R.string.info_price), app.priceLabel.ifBlank { stringResource(R.string.price_free) })
        InfoRow(stringResource(R.string.info_category), (listOfNotNull(app.primaryGenreName) + app.genres).distinct().joinToString("、"))
        InfoRow(stringResource(R.string.info_size), app.sizeBytes?.let(::formatBytes) ?: "—")
        InfoRow(stringResource(R.string.info_compatibility), stringResource(R.string.info_compatibility_value, app.minimumOsVersion ?: "—"))
        InfoRow(stringResource(R.string.info_age_rating), app.trackContentRating ?: app.contentAdvisoryRating ?: "—")
        val languages = app.languageCodesISO2A
        InfoRow(
            stringResource(R.string.info_language),
            when {
                languages.isEmpty() -> "—"
                languages.size <= 4 -> languages.joinToString("、")
                else -> stringResource(R.string.info_languages_count, languages.take(3).joinToString("、"), languages.size)
            },
        )
        InfoRow(stringResource(R.string.info_updated), shortDate(app.currentVersionReleaseDate))
        InfoRow(stringResource(R.string.info_released), shortDate(app.releaseDate))
        InfoRow(
            stringResource(R.string.info_current_version_rating),
            stringResource(R.string.info_rating_count, app.averageUserRatingForCurrentVersion ?: 0.0, formatCount(app.userRatingCountForCurrentVersion)),
        )
        if (app.isGameCenterEnabled == true) InfoRow(stringResource(R.string.info_game_center), stringResource(R.string.info_supported))
        app.features.takeIf { it.isNotEmpty() }?.let { InfoRow(stringResource(R.string.info_features), it.joinToString("、")) }
        InfoRow(stringResource(R.string.info_region), "${flagEmoji(country)} ${Countries.name(country)}")
        app.trackViewUrl?.let { url ->
            Row(Modifier.padding(top = 6.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                SoftButton(
                    stringResource(R.string.detail_app_store_web),
                    onClick = { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url))) },
                    icon = Icons.AutoMirrored.Rounded.OpenInNew,
                    height = 36.dp,
                )
                app.sellerUrl?.let { seller ->
                    SoftButton(
                        stringResource(R.string.detail_developer_site),
                        onClick = { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(seller))) },
                        height = 36.dp,
                    )
                }
            }
        }
    }
}

@Composable
fun ExpandableText(text: String, collapsedLines: Int = 5) {
    var expanded by remember { mutableStateOf(false) }
    Column(Modifier.animateContentSize()) {
        Text(
            text,
            style = MaterialTheme.typography.bodyMedium,
            maxLines = if (expanded) Int.MAX_VALUE else collapsedLines,
            overflow = TextOverflow.Ellipsis,
        )
        if (text.lines().size > collapsedLines || text.length > 200) {
            Text(
                if (expanded) stringResource(R.string.detail_collapse) else stringResource(R.string.detail_expand),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.primary,
                fontWeight = FontWeight.SemiBold,
                modifier = Modifier
                    .padding(top = 6.dp)
                    .clip(RoundedCornerShape(6.dp))
                    .clickable { expanded = !expanded }
                    .padding(vertical = 4.dp),
            )
        }
    }
}
