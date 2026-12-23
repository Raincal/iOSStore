package com.ipadownload.ui.me

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.Logout
import androidx.compose.material.icons.automirrored.rounded.MenuBook
import androidx.compose.material.icons.automirrored.rounded.OpenInNew
import androidx.compose.material.icons.rounded.AutoFixHigh
import androidx.compose.material.icons.rounded.Badge
import androidx.compose.material.icons.rounded.Fingerprint
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.Key
import androidx.compose.material.icons.rounded.Layers
import androidx.compose.material.icons.rounded.Download
import androidx.compose.material.icons.rounded.Memory
import androidx.compose.material.icons.rounded.Person
import androidx.compose.material.icons.rounded.PhoneAndroid
import androidx.compose.material.icons.rounded.PhoneIphone
import androidx.compose.material.icons.rounded.Public
import androidx.compose.material.icons.rounded.RemoveCircleOutline
import androidx.compose.material.icons.rounded.Storefront
import androidx.compose.material.icons.rounded.Sync
import androidx.compose.material.icons.rounded.Verified
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Icon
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
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextDecoration
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.ipadownload.BuildConfig
import com.ipadownload.core.Account
import com.ipadownload.core.DownloadEligibility
import com.ipadownload.core.EngineException
import com.ipadownload.core.EnvironmentStatus
import com.ipadownload.core.FairPlayImporter
import com.ipadownload.core.IPhoneKeyMaker
import com.ipadownload.data.Countries
import com.ipadownload.download.formatBytes
import com.ipadownload.idroid.IDroid
import com.ipadownload.ui.Actions
import com.ipadownload.ui.Routes
import com.ipadownload.ui.components.CountryPickerDialog
import com.ipadownload.ui.components.PageHeader
import com.ipadownload.ui.components.ParallelDownloadsDialog
import com.ipadownload.ui.components.SettingRow
import com.ipadownload.ui.components.SettingSwitch
import com.ipadownload.ui.components.SettingsGroup
import com.ipadownload.ui.components.SoftButton
import com.ipadownload.ui.components.StatusPill
import com.ipadownload.ui.components.copyText
import com.ipadownload.ui.components.flagEmoji
import com.ipadownload.ui.components.toast
import com.ipadownload.ui.theme.LocalBrand
import com.ipadownload.ui.theme.StatusColors
import kotlinx.coroutines.launch

@Composable
fun MeScreen(actions: Actions) {
    val graph = actions.graph
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val account by graph.session.account.collectAsState()
    val authorization by graph.session.authorization.collectAsState()
    val keyMakerState by graph.iphoneKeyMaker.state.collectAsState()
    val autoDecrypt by graph.settings.autoDecrypt.collectAsState()
    val autoInstall by graph.settings.autoInstall.collectAsState()
    val autoLicense by graph.settings.autoLicense.collectAsState()
    val maxConcurrentDownloads by graph.settings.maxConcurrentDownloads.collectAsState()
    val country by graph.settings.country.collectAsState()
    var environment by remember { mutableStateOf<EnvironmentStatus?>(null) }
    var busy by remember { mutableStateOf(false) }
    var confirmLogout by remember { mutableStateOf(false) }
    var confirmRemoveAuth by rememberSaveable { mutableStateOf(false) }
    var pickingCountry by remember { mutableStateOf(false) }
    var pickingConcurrency by remember { mutableStateOf(false) }
    var makingIPhoneKey by rememberSaveable { mutableStateOf(false) }
    val canMakeIPhoneKey = remember { IPhoneKeyMaker.available(context) }
    val idroid = remember { IDroid.info(context) }

    LaunchedEffect(Unit) {
        environment = runCatching { graph.engine.environmentStatus() }.getOrNull()
        graph.session.refreshAuthorization()
    }

    val importer = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        busy = true
        scope.launch {
            try {
                FairPlayImporter.importFromUri(context, graph, uri)
                context.toast(context.getString(R.string.me_auth_import_ok))
            } catch (e: EngineException) {
                context.toast(context.getString(R.string.downloads_import_failed, e.display))
            } catch (e: Exception) {
                context.toast(context.getString(R.string.downloads_import_failed, e.message ?: ""))
            } finally {
                busy = false
            }
        }
    }

    Column(
        Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState()),
    ) {
        PageHeader(stringResource(R.string.me_title))
        ProfileCard(account, onLogin = actions.requestLogin)

        SettingsGroup(stringResource(R.string.me_group_prefs)) {
            val accountCountry = account?.country?.uppercase()
            val regionMismatch = DownloadEligibility.isRegionMismatch(accountCountry, country)
            SettingRow(
                stringResource(R.string.me_browse_region),
                subtitle = if (regionMismatch && accountCountry != null) {
                    stringResource(R.string.me_browse_region_mismatch, Countries.name(accountCountry))
                } else {
                    null
                },
                icon = Icons.Rounded.Public,
                value = "${flagEmoji(country)} ${Countries.name(country)}",
                onClick = { pickingCountry = true },
            )
            SettingSwitch(
                stringResource(R.string.me_auto_license),
                subtitle = stringResource(R.string.me_auto_license_sub),
                icon = Icons.Rounded.Verified,
                checked = autoLicense,
                onChange = graph.settings::setAutoLicense,
            )
            SettingSwitch(
                stringResource(R.string.me_auto_decrypt),
                subtitle = stringResource(R.string.me_auto_decrypt_sub),
                icon = Icons.Rounded.AutoFixHigh,
                checked = autoDecrypt,
                onChange = graph.settings::setAutoDecrypt,
            )
            SettingSwitch(
                stringResource(R.string.me_auto_install),
                subtitle = stringResource(R.string.me_auto_install_sub),
                icon = Icons.Rounded.PhoneAndroid,
                checked = autoInstall,
                onChange = graph.settings::setAutoInstall,
            )
            SettingRow(
                stringResource(R.string.me_parallel_downloads),
                subtitle = stringResource(R.string.me_parallel_downloads_sub),
                icon = Icons.Rounded.Download,
                value = stringResource(R.string.me_parallel_downloads_value, maxConcurrentDownloads),
                onClick = { pickingConcurrency = true },
            )
        }

        SettingsGroup(stringResource(R.string.me_group_fairplay)) {
            SettingRow(
                stringResource(R.string.me_auth_status),
                icon = Icons.Rounded.Key,
                subtitle = authorization.error ?: authSources(authorization),
                trailing = {
                    if (authorization.available) StatusPill(stringResource(R.string.me_auth_imported), StatusColors.success)
                    else StatusPill(stringResource(R.string.me_auth_not_imported), StatusColors.warning)
                },
            )
            SettingRow(
                if (authorization.available) stringResource(R.string.me_replace_auth) else stringResource(R.string.me_import_auth),
                subtitle = stringResource(R.string.me_auth_file_sub),
                icon = Icons.Rounded.FolderOpen,
                onClick = { if (!busy) importer.launch(arrayOf("*/*")) },
            )
            if (canMakeIPhoneKey) {
                SettingRow(
                    stringResource(R.string.iphone_key_row),
                    subtitle = stringResource(
                        if (keyMakerState.running) R.string.iphone_key_row_running else R.string.iphone_key_row_sub,
                    ),
                    icon = Icons.Rounded.PhoneIphone,
                    onClick = {
                        when {
                            keyMakerState.running -> makingIPhoneKey = true
                            account == null -> {
                                context.toast(context.getString(R.string.toast_need_login))
                                actions.requestLogin()
                            }
                            !busy -> makingIPhoneKey = true
                        }
                    },
                )
            }
            SettingRow(
                stringResource(R.string.me_auth_guide),
                icon = Icons.AutoMirrored.Rounded.MenuBook,
                onClick = { actions.nav.navigate(Routes.FairPlayGuide) },
            )
            if (authorization.available) {
                SettingRow(
                    stringResource(R.string.me_remove_auth),
                    icon = Icons.Rounded.RemoveCircleOutline,
                    danger = true,
                    chevron = false,
                    onClick = { confirmRemoveAuth = true },
                )
            }
        }

        SettingsGroup("iDroid") {
            SettingRow(
                "iDroid",
                subtitle = if (idroid.installed) {
                    listOfNotNull(stringResource(R.string.me_idroid_installed_sub), idroid.versionName?.let { stringResource(R.string.me_idroid_version, it) }).joinToString("\n")
                } else {
                    stringResource(R.string.me_idroid_missing_sub)
                },
                icon = Icons.Rounded.PhoneAndroid,
                trailing = {
                    if (idroid.installed) StatusPill(stringResource(R.string.me_idroid_installed), StatusColors.success)
                    else StatusPill(stringResource(R.string.me_idroid_not_installed), StatusColors.warning)
                },
            )
            if (idroid.installed) {
                SettingRow(stringResource(R.string.me_open_idroid), icon = Icons.AutoMirrored.Rounded.OpenInNew, onClick = { IDroid.openLauncher(context) })
            } else {
                SettingRow(stringResource(R.string.me_download_idroid), icon = Icons.Rounded.Download, onClick = { IDroid.openReleases(context) })
            }
        }

        account?.let { current ->
            SettingsGroup(stringResource(R.string.me_group_account)) {
                SettingRow("Storefront", icon = Icons.Rounded.Storefront, value = current.storeFront)
                SettingRow(
                    "DSID",
                    icon = Icons.Rounded.Badge,
                    value = current.directoryServicesId,
                    chevron = false,
                    onClick = { context.copyText("DSID", current.directoryServicesId) },
                )
                SettingRow(stringResource(R.string.me_logout), icon = Icons.AutoMirrored.Rounded.Logout, danger = true, chevron = false, onClick = { confirmLogout = true })
            }
        }

        SettingsGroup(stringResource(R.string.me_group_runtime)) {
            val env = environment
            SettingRow(stringResource(R.string.me_unicorn), icon = Icons.Rounded.Memory, value = env?.unicorn?.version?.let { "v$it" } ?: env?.unicorn?.error ?: "—")
            SettingRow(
                stringResource(R.string.me_apple_frameworks),
                icon = Icons.Rounded.Layers,
                value = if (env?.assets?.ok == true) stringResource(R.string.me_cached, formatBytes(env.assets.bytes)) else stringResource(R.string.me_not_cached),
            )
            SettingRow(
                stringResource(R.string.me_device_id),
                icon = Icons.Rounded.Fingerprint,
                value = env?.hardware?.id ?: "—",
                chevron = false,
                onClick = env?.hardware?.id?.let { id -> { context.copyText(context.getString(R.string.me_device_id), id) } },
            )
            SettingRow(
                stringResource(R.string.me_download_dir),
                icon = Icons.Rounded.FolderOpen,
                value = stringResource(R.string.me_download_dir_value),
                chevron = false,
                onClick = { context.copyText(context.getString(R.string.me_download_dir), graph.downloads.root.absolutePath) },
            )
            SettingRow(stringResource(R.string.me_reverify), icon = Icons.Rounded.Sync, onClick = actions.reverify)
        }

        Column(
            Modifier
                .fillMaxWidth()
                .padding(horizontal = 32.dp, vertical = 20.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Text(stringResource(R.string.me_about_version, stringResource(R.string.app_name), BuildConfig.VERSION_NAME), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            Spacer(Modifier.height(4.dp))
            Text(
                stringResource(R.string.me_about),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.outline,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(6.dp))
            Text(
                stringResource(R.string.me_open_source_licenses),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                textDecoration = TextDecoration.Underline,
                modifier = Modifier
                    .clip(CircleShape)
                    .clickable { actions.nav.navigate(Routes.OpenSourceLicenses) }
                    .padding(horizontal = 12.dp, vertical = 4.dp),
            )
        }
        Spacer(Modifier.height(12.dp))
    }

    if (confirmLogout) {
        AlertDialog(
            onDismissRequest = { confirmLogout = false },
            title = { Text(stringResource(R.string.me_logout_title)) },
            text = { Text(stringResource(R.string.me_logout_text)) },
            confirmButton = {
                TextButton(onClick = {
                    confirmLogout = false
                    scope.launch {
                        runCatching { graph.session.logout() }
                            .onFailure { context.toast(context.getString(R.string.me_logout_failed, it.message ?: "")) }
                    }
                }) { Text(stringResource(R.string.me_logout), color = StatusColors.danger) }
            },
            dismissButton = { TextButton(onClick = { confirmLogout = false }) { Text(stringResource(R.string.action_cancel)) } },
            containerColor = MaterialTheme.colorScheme.surfaceContainer,
        )
    }
    if (confirmRemoveAuth) {
        AlertDialog(
            onDismissRequest = { confirmRemoveAuth = false },
            title = { Text(stringResource(R.string.me_remove_auth_title)) },
            text = { Text(stringResource(R.string.me_remove_auth_text)) },
            confirmButton = {
                TextButton(onClick = {
                    confirmRemoveAuth = false
                    scope.launch {
                        runCatching { graph.engine.removeAuthorization() }
                        graph.session.refreshAuthorization()
                    }
                }) { Text(stringResource(R.string.me_remove_auth), color = StatusColors.danger) }
            },
            dismissButton = { TextButton(onClick = { confirmRemoveAuth = false }) { Text(stringResource(R.string.action_cancel)) } },
            containerColor = MaterialTheme.colorScheme.surfaceContainer,
        )
    }
    if (makingIPhoneKey) {
        IPhoneKeyDialog(graph, onDismiss = { makingIPhoneKey = false })
    }
    if (pickingCountry) {
        CountryPickerDialog(
            current = country,
            accountCountry = account?.country,
            onDismiss = { pickingCountry = false },
        ) {
            graph.settings.setCountry(it)
            pickingCountry = false
        }
    }
    if (pickingConcurrency) {
        ParallelDownloadsDialog(
            current = maxConcurrentDownloads,
            onDismiss = { pickingConcurrency = false },
            onPick = {
                graph.settings.setMaxConcurrentDownloads(it)
                pickingConcurrency = false
            },
        )
    }
}

@Composable
private fun ProfileCard(account: Account?, onLogin: () -> Unit) {
    val brand = LocalBrand.current
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp, vertical = 6.dp),
        shape = MaterialTheme.shapes.large,
        color = MaterialTheme.colorScheme.surfaceContainer,
    ) {
        Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(
                Modifier
                    .size(56.dp)
                    .clip(CircleShape)
                    .background(
                        if (account != null) Brush.linearGradient(listOf(brand.mint, brand.sky))
                        else Brush.linearGradient(listOf(brand.glow, brand.glow))
                    ),
                contentAlignment = Alignment.Center,
            ) {
                if (account != null) {
                    val initial = (account.name.ifBlank { account.email }).trim().firstOrNull()?.uppercase() ?: "A"
                    Text(initial, color = Color.White, fontSize = 22.sp, fontWeight = FontWeight.Bold)
                } else {
                    Icon(Icons.Rounded.Person, null, tint = MaterialTheme.colorScheme.primary, modifier = Modifier.size(28.dp))
                }
            }
            Spacer(Modifier.width(14.dp))
            Column(Modifier.weight(1f)) {
                if (account != null) {
                    Text(
                        account.name.ifBlank { account.email },
                        style = MaterialTheme.typography.titleMedium,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    val region = account.country?.let { "${flagEmoji(it)} ${Countries.name(it)} App Store" } ?: account.storeFront
                    Text(
                        if (account.name.isNotBlank()) "${account.email}\n$region" else region,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                } else {
                    Text(stringResource(R.string.me_not_signed_in), style = MaterialTheme.typography.titleMedium)
                    Text(
                        stringResource(R.string.me_not_signed_in_sub),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }
            if (account == null) {
                Spacer(Modifier.width(8.dp))
                SoftButton(stringResource(R.string.action_login), onClick = onLogin, height = 36.dp)
            }
        }
    }
}

/** Which keys are imported: the Mac authorization, iPhone keys, or both. */
@Composable
private fun authSources(authorization: com.ipadownload.core.AuthorizationStatus): String? {
    val parts = buildList {
        if (authorization.mac) add(stringResource(R.string.me_auth_source_mac))
        when {
            authorization.iphoneKeys == 1 -> add(stringResource(R.string.me_auth_source_iphone))
            authorization.iphoneKeys > 1 -> add(stringResource(R.string.me_auth_source_iphone_count, authorization.iphoneKeys))
        }
    }
    return parts.takeIf { it.isNotEmpty() }?.joinToString(" · ")
}
