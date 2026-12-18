package com.ipadownload.ui

import android.net.Uri
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.consumeWindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Explore
import androidx.compose.material.icons.outlined.FileDownload
import androidx.compose.material.icons.outlined.LocalMall
import androidx.compose.material.icons.outlined.Person
import androidx.compose.material.icons.rounded.Explore
import androidx.compose.material.icons.rounded.FileDownload
import androidx.compose.material.icons.rounded.LocalMall
import androidx.compose.material.icons.rounded.Person
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Badge
import androidx.compose.material3.BadgedBox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.navigation.NavGraph.Companion.findStartDestination
import androidx.navigation.NavHostController
import androidx.navigation.NavType
import androidx.navigation.compose.NavHost
import androidx.navigation.compose.composable
import androidx.navigation.compose.currentBackStackEntryAsState
import androidx.navigation.compose.rememberNavController
import androidx.navigation.navArgument
import com.ipadownload.AppGraph
import com.ipadownload.BuildConfig
import com.ipadownload.R
import com.ipadownload.MainActivity
import com.ipadownload.core.DownloadCheckResult
import com.ipadownload.core.DownloadEligibility
import com.ipadownload.core.EngineException
import com.ipadownload.core.FairPlayImporter
import com.ipadownload.data.Countries
import com.ipadownload.data.Settings
import com.ipadownload.download.AppDownloadState
import com.ipadownload.download.DecryptState
import com.ipadownload.download.DownloadMatcher
import com.ipadownload.download.EnqueueResult
import com.ipadownload.download.formatBytes
import com.ipadownload.ui.components.BrandLogo
import com.ipadownload.ui.components.flagEmoji
import com.ipadownload.ui.components.toast
import com.ipadownload.ui.theme.StatusColors
import com.ipadownload.ui.detail.AppDetailScreen
import com.ipadownload.ui.detail.DeveloperScreen
import com.ipadownload.ui.detail.ReviewsScreen
import com.ipadownload.ui.detail.VersionsScreen
import com.ipadownload.ui.downloads.DownloadsScreen
import com.ipadownload.ui.fairplay.FairPlayGuideScreen
import com.ipadownload.ui.home.HomeScreen
import com.ipadownload.ui.library.LibraryScreen
import com.ipadownload.ui.login.LoginScreen
import com.ipadownload.ui.me.MeScreen
import com.ipadownload.ui.me.OpenSourceLicensesScreen
import com.ipadownload.ui.setup.SetupScreen
import kotlinx.coroutines.flow.MutableStateFlow

private enum class Phase { Setup, Login, AuthGuide, Main }

@Composable
fun IpaDownloadRoot(graph: AppGraph, pendingLink: MutableStateFlow<MainActivity.Link?>) {
    var phase by rememberSaveable { mutableStateOf(Phase.Setup) }
    var generation by rememberSaveable { mutableIntStateOf(0) }
    val context = LocalContext.current
    val link by pendingLink.collectAsState()
    val hydrated by graph.session.hydrated.collectAsState()
    val needsSetup = phase != Phase.Setup && graph.settings.preparedVersion != Settings.ENVIRONMENT_VERSION
    val needsHydration = phase != Phase.Setup && !hydrated

    // Process-death recovery: rememberSaveable restores `phase` (e.g. Phase.Main) across a
    // killed background process, bypassing SetupScreen. Hydrate the saved Apple account &
    // FairPlay status from disk before rendering MainScreen so the app never appears logged out.
    LaunchedEffect(phase, hydrated) {
        if (phase == Phase.Setup) return@LaunchedEffect
        if (graph.settings.preparedVersion != Settings.ENVIRONMENT_VERSION) {
            phase = Phase.Setup
            return@LaunchedEffect
        }
        if (!hydrated) {
            val ok = graph.session.ensureHydrated()
            if (!ok) {
                phase = Phase.Setup
            }
        }
    }

    LaunchedEffect(phase, hydrated, link) {
        if (phase == Phase.Setup || !hydrated) return@LaunchedEffect
        val uri = link?.importFpauthUri ?: return@LaunchedEffect
        pendingLink.value = link?.copy(importFpauthUri = null)?.takeIf { it.tab != null || it.appId != null }
        try {
            val bytes = FairPlayImporter.importFromUri(context, graph, uri)
            context.toast(context.getString(R.string.toast_fpauth_imported, formatBytes(bytes)))
        } catch (e: EngineException) {
            context.toast(context.getString(R.string.toast_fpauth_failed, e.display))
        } catch (e: Exception) {
            context.toast(context.getString(R.string.toast_fpauth_failed, e.message ?: ""))
        }
    }

    if (needsSetup || needsHydration) {
        SessionRestoreSplash()
        return
    }

    when (phase) {
        Phase.Setup -> SetupScreen { signedIn -> phase = if (signedIn) Phase.Main else Phase.Login }
        Phase.Login -> LoginScreen(
            vmKey = "login-$generation",
            onSignedIn = {
                phase = if (graph.session.authorization.value.available) Phase.Main else Phase.AuthGuide
            },
            onSkip = { phase = Phase.Main },
        )
        Phase.AuthGuide -> FairPlayGuideScreen(
            graph = graph,
            afterLogin = true,
            onDone = { phase = Phase.Main },
        )
        Phase.Main -> MainScreen(
            graph = graph,
            pendingLink = pendingLink,
            onLogin = { generation++; phase = Phase.Login },
            onReverify = {
                graph.environment.start(forceFull = true)
                phase = Phase.Setup
            },
        )
    }
}

@Composable
private fun SessionRestoreSplash() {
    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
        Column(
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.Center,
        ) {
            BrandLogo(72.dp)
            Spacer(Modifier.height(20.dp))
            CircularProgressIndicator(
                modifier = Modifier.size(24.dp),
                strokeWidth = 2.5.dp,
                color = MaterialTheme.colorScheme.primary,
            )
        }
    }
}

object Routes {
    const val Home = "home"
    const val Library = "library"
    const val Downloads = "downloads"
    const val Me = "me"
    const val FairPlayGuide = "fairplay_guide"
    const val OpenSourceLicenses = "open_source_licenses"

    fun app(id: Long, country: String? = null) = "app/$id" + (country?.let { "?country=$it" } ?: "")
    fun versions(id: Long, bundleId: String, name: String, icon: String?) =
        "versions/$id?bundle=${Uri.encode(bundleId)}&name=${Uri.encode(name)}&icon=${Uri.encode(icon.orEmpty())}"
    fun reviews(id: Long, name: String) = "reviews/$id?name=${Uri.encode(name)}"
    fun developer(id: Long, name: String) = "developer/$id?name=${Uri.encode(name)}"
}

private data class Tab(val route: String, @androidx.annotation.StringRes val labelRes: Int, val icon: ImageVector, val selectedIcon: ImageVector)

private val tabs = listOf(
    Tab(Routes.Home, R.string.tab_discover, Icons.Outlined.Explore, Icons.Rounded.Explore),
    Tab(Routes.Library, R.string.tab_library, Icons.Outlined.LocalMall, Icons.Rounded.LocalMall),
    Tab(Routes.Downloads, R.string.tab_downloads, Icons.Outlined.FileDownload, Icons.Rounded.FileDownload),
    Tab(Routes.Me, R.string.tab_me, Icons.Outlined.Person, Icons.Rounded.Person),
)

data class PendingDownloadGuard(
    val id: Long,
    val bundleId: String,
    val name: String,
    val icon: String?,
    val version: String,
    val externalVersionId: String,
    val reason: DownloadCheckResult,
)

/** Shared actions reachable from every screen. */
class Actions(
    val graph: AppGraph,
    val nav: NavHostController,
    val context: android.content.Context,
    val requestLogin: () -> Unit,
    val reverify: () -> Unit,
    private val notify: (String) -> Unit,
    private val onGuard: (PendingDownloadGuard) -> Unit = {},
) {
    fun openApp(id: Long, country: String? = null) = nav.navigate(Routes.app(id, country))

    /** Switch to one of the bottom tabs. */
    fun openTab(route: String) = selectTab(nav, route)

    /**
     * Queue a download (latest or a specific external version).
     * When [appRegion] mismatches the signed-in Apple ID's region, or when [isPaid] is true,
     * displays a clear guidance dialog instead of silently queuing a failing download.
     */
    fun download(
        id: Long,
        bundleId: String,
        name: String,
        icon: String?,
        version: String,
        externalVersionId: String = "",
        appRegion: String? = null,
        isPaid: Boolean = false,
        priceLabel: String? = null,
    ) {
        when (val existing = DownloadMatcher.stateFor(graph.downloads.tasks.value, id, bundleId, version, externalVersionId)) {
            is AppDownloadState.Queued, is AppDownloadState.Downloading -> {
                notify(context.getString(R.string.toast_already_downloading, name))
                return
            }
            is AppDownloadState.Downloaded -> {
                val ver = existing.task.version.ifBlank { version }.trim()
                notify(
                    if (ver.isNotEmpty()) context.getString(R.string.toast_already_downloaded, name, "v$ver")
                    else context.getString(R.string.toast_already_downloaded_plain, name),
                )
                return
            }
            AppDownloadState.Idle -> Unit
        }
        val check = DownloadEligibility.check(
            accountCountry = graph.session.account.value?.country,
            appRegion = appRegion,
            isPaid = isPaid,
            priceLabel = priceLabel,
        )
        if (check != DownloadCheckResult.Allowed) {
            onGuard(
                PendingDownloadGuard(
                    id = id,
                    bundleId = bundleId,
                    name = name,
                    icon = icon,
                    version = version,
                    externalVersionId = externalVersionId,
                    reason = check,
                ),
            )
            return
        }
        enqueueDownload(id, bundleId, name, icon, version, externalVersionId)
    }

    internal fun enqueueDownload(
        id: Long,
        bundleId: String,
        name: String,
        icon: String?,
        version: String,
        externalVersionId: String = "",
    ) {
        if (graph.session.account.value == null) {
            notify(context.getString(R.string.toast_need_login))
            requestLogin()
            return
        }
        when (val result = graph.downloads.enqueue(id, bundleId, name, icon, version, externalVersionId)) {
            is EnqueueResult.Started -> notify(context.getString(R.string.toast_queued, name))
            is EnqueueResult.AlreadyActive -> notify(context.getString(R.string.toast_already_downloading, name))
            is EnqueueResult.AlreadyDownloaded -> {
                val ver = result.task.version.ifBlank { version }.trim()
                notify(
                    if (ver.isNotEmpty()) context.getString(R.string.toast_already_downloaded, name, "v$ver")
                    else context.getString(R.string.toast_already_downloaded_plain, name),
                )
            }
        }
    }
}

@Composable
private fun MainScreen(
    graph: AppGraph,
    pendingLink: MutableStateFlow<MainActivity.Link?>,
    onLogin: () -> Unit,
    onReverify: () -> Unit,
) {
    val nav = rememberNavController()
    val context = LocalContext.current
    var guardDialog by remember { mutableStateOf<PendingDownloadGuard?>(null) }
    val actions = Actions(
        graph = graph,
        nav = nav,
        context = context.applicationContext,
        requestLogin = onLogin,
        reverify = onReverify,
        notify = { context.toast(it) },
        onGuard = { guardDialog = it },
    )
    val backStack by nav.currentBackStackEntryAsState()
    val route = backStack?.destination?.route
    val tasks by graph.downloads.tasks.collectAsState()
    val active = tasks.count { it.active || it.decryptState == DecryptState.Running }
    val link by pendingLink.collectAsState()

    LaunchedEffect(link) {
        val target = link ?: return@LaunchedEffect
        if (target.tab == null && target.appId == null) return@LaunchedEffect
        pendingLink.value = target.copy(tab = null, appId = null, country = null)
            .takeIf { it.importFpauthUri != null }
        // Debug builds only: `--es tab login` opens the sign-in screen for UI checks.
        if (BuildConfig.DEBUG && target.tab == "login") {
            onLogin()
            return@LaunchedEffect
        }
        target.tab?.let { selectTab(nav, it) }
        target.appId?.let { nav.navigate(Routes.app(it, target.country)) }
    }

    Scaffold(
        containerColor = MaterialTheme.colorScheme.background,
        bottomBar = {
            if (tabs.any { it.route == route }) {
                Column {
                    HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.6f))
                    NavigationBar(
                        containerColor = MaterialTheme.colorScheme.surfaceContainer,
                        tonalElevation = 0.dp,
                    ) {
                        tabs.forEach { tab ->
                            val selected = route == tab.route
                            val label = stringResource(tab.labelRes)
                            NavigationBarItem(
                                selected = selected,
                                onClick = { selectTab(nav, tab.route) },
                                icon = {
                                    val icon = if (selected) tab.selectedIcon else tab.icon
                                    if (tab.route == Routes.Downloads && active > 0) {
                                        BadgedBox(badge = { Badge(containerColor = MaterialTheme.colorScheme.primary) { Text("$active") } }) {
                                            Icon(icon, label)
                                        }
                                    } else {
                                        Icon(icon, label)
                                    }
                                },
                                label = {
                                    Text(label, fontSize = 12.sp, fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Medium)
                                },
                                colors = NavigationBarItemDefaults.colors(
                                    selectedIconColor = MaterialTheme.colorScheme.primary,
                                    selectedTextColor = MaterialTheme.colorScheme.primary,
                                    indicatorColor = MaterialTheme.colorScheme.primaryContainer,
                                    unselectedIconColor = MaterialTheme.colorScheme.onSurfaceVariant,
                                    unselectedTextColor = MaterialTheme.colorScheme.onSurfaceVariant,
                                ),
                            )
                        }
                    }
                }
            }
        },
    ) { padding ->
        NavHost(
            nav,
            startDestination = Routes.Home,
            modifier = Modifier
                .padding(padding)
                .consumeWindowInsets(padding),
        ) {
            composable(Routes.Home) { HomeScreen(actions) }
            composable(Routes.Library) { LibraryScreen(actions) }
            composable(Routes.Downloads) { DownloadsScreen(actions) }
            composable(Routes.Me) { MeScreen(actions) }
            composable(Routes.FairPlayGuide) {
                FairPlayGuideScreen(
                    graph = graph,
                    afterLogin = false,
                    onDone = { nav.popBackStack() },
                )
            }
            composable(Routes.OpenSourceLicenses) {
                OpenSourceLicensesScreen(onBack = { nav.popBackStack() })
            }
            composable(
                "app/{id}?country={country}",
                arguments = listOf(
                    navArgument("id") { type = NavType.LongType },
                    navArgument("country") { type = NavType.StringType; nullable = true; defaultValue = null },
                ),
            ) { entry ->
                AppDetailScreen(actions, entry.arguments!!.getLong("id"), entry.arguments?.getString("country"))
            }
            composable(
                "versions/{id}?bundle={bundle}&name={name}&icon={icon}",
                arguments = listOf(
                    navArgument("id") { type = NavType.LongType },
                    navArgument("bundle") { type = NavType.StringType; defaultValue = "" },
                    navArgument("name") { type = NavType.StringType; defaultValue = "" },
                    navArgument("icon") { type = NavType.StringType; defaultValue = "" },
                ),
            ) { entry ->
                val args = entry.arguments!!
                VersionsScreen(
                    actions,
                    args.getLong("id"),
                    args.getString("bundle").orEmpty(),
                    args.getString("name").orEmpty(),
                    args.getString("icon")?.takeIf { it.isNotEmpty() },
                )
            }
            composable(
                "reviews/{id}?name={name}",
                arguments = listOf(
                    navArgument("id") { type = NavType.LongType },
                    navArgument("name") { type = NavType.StringType; defaultValue = "" },
                ),
            ) { entry ->
                ReviewsScreen(actions, entry.arguments!!.getLong("id"), entry.arguments?.getString("name").orEmpty())
            }
            composable(
                "developer/{id}?name={name}",
                arguments = listOf(
                    navArgument("id") { type = NavType.LongType },
                    navArgument("name") { type = NavType.StringType; defaultValue = "" },
                ),
            ) { entry ->
                DeveloperScreen(actions, entry.arguments!!.getLong("id"), entry.arguments?.getString("name").orEmpty())
            }
        }
    }

    guardDialog?.let { pending ->
        when (val reason = pending.reason) {
            is DownloadCheckResult.RegionMismatch -> {
                val appRegionLabel = "${flagEmoji(reason.appRegion)} ${Countries.name(reason.appRegion)}"
                val accountRegionLabel = "${flagEmoji(reason.accountRegion)} ${Countries.name(reason.accountRegion)}"
                AlertDialog(
                    onDismissRequest = { guardDialog = null },
                    title = { Text(stringResource(R.string.guard_region_title)) },
                    text = {
                        Text(
                            stringResource(
                                R.string.guard_region_body,
                                pending.name,
                                appRegionLabel,
                                accountRegionLabel,
                            ),
                        )
                    },
                    confirmButton = {
                        TextButton(
                            onClick = {
                                graph.settings.setCountry(reason.accountRegion, explicit = false)
                                guardDialog = null
                            },
                        ) {
                            Text(
                                stringResource(R.string.guard_region_switch_btn, Countries.name(reason.accountRegion)),
                                color = MaterialTheme.colorScheme.primary,
                            )
                        }
                    },
                    dismissButton = {
                        TextButton(onClick = { guardDialog = null }) {
                            Text(stringResource(R.string.action_got_it))
                        }
                    },
                    containerColor = MaterialTheme.colorScheme.surfaceContainer,
                )
            }
            is DownloadCheckResult.PaidApp -> {
                val pricePart = if (reason.priceLabel.isNotBlank()) " (${reason.priceLabel})" else ""
                AlertDialog(
                    onDismissRequest = { guardDialog = null },
                    title = { Text(stringResource(R.string.guard_paid_title)) },
                    text = {
                        Text(
                            stringResource(
                                R.string.guard_paid_body,
                                pending.name,
                                pricePart,
                            ),
                        )
                    },
                    confirmButton = {
                        TextButton(onClick = { guardDialog = null }) {
                            Text(stringResource(R.string.action_got_it), color = MaterialTheme.colorScheme.primary)
                        }
                    },
                    dismissButton = {
                        TextButton(
                            onClick = {
                                guardDialog = null
                                actions.enqueueDownload(
                                    pending.id,
                                    pending.bundleId,
                                    pending.name,
                                    pending.icon,
                                    pending.version,
                                    pending.externalVersionId,
                                )
                            },
                        ) {
                            Text(stringResource(R.string.guard_paid_already_bought), color = StatusColors.warning)
                        }
                    },
                    containerColor = MaterialTheme.colorScheme.surfaceContainer,
                )
            }
            DownloadCheckResult.Allowed -> Unit
        }
    }
}

private fun selectTab(nav: NavHostController, requested: String) {
    // Older links ("search", "charts") open the merged Discover tab.
    val route = if (tabs.any { it.route == requested }) requested else Routes.Home
    nav.navigate(route) {
        popUpTo(nav.graph.findStartDestination().id) { saveState = true }
        launchSingleTop = true
        restoreState = true
    }
}
