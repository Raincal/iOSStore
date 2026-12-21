package com.ipadownload.ui.fairplay

import android.content.Intent
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.animateContentSize
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.ContentCopy
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.Key
import androidx.compose.material.icons.rounded.KeyboardArrowDown
import androidx.compose.material.icons.rounded.KeyboardArrowUp
import androidx.compose.material.icons.rounded.PhoneIphone
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.SaveAlt
import androidx.compose.material.icons.rounded.Share
import androidx.compose.material.icons.rounded.Usb
import androidx.compose.material.icons.rounded.Wifi
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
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
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.content.FileProvider
import com.ipadownload.AppGraph
import com.ipadownload.R
import com.ipadownload.core.EngineException
import com.ipadownload.core.ErrorFormatter
import com.ipadownload.core.FairPlayImporter
import com.ipadownload.core.IPhoneKeyMaker
import com.ipadownload.download.formatBytes
import com.ipadownload.fpauth.AdbStepCommands
import com.ipadownload.fpauth.FpauthCliBundle
import com.ipadownload.fpauth.FpauthInboxWatcher
import com.ipadownload.fpauth.FpauthLanServer
import com.ipadownload.fpauth.LanServerInfo
import com.ipadownload.fpauth.PreparedCliFiles
import com.ipadownload.ui.components.GetButton
import com.ipadownload.ui.components.IconBadge
import com.ipadownload.ui.components.PrimaryButton
import com.ipadownload.ui.components.SectionCard
import com.ipadownload.ui.components.SoftButton
import com.ipadownload.ui.components.StatusPill
import com.ipadownload.ui.components.TopBar
import com.ipadownload.ui.components.copyText
import com.ipadownload.ui.components.toast
import com.ipadownload.ui.me.IPhoneKeyDialog
import com.ipadownload.ui.theme.StatusColors
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

private enum class TransferMethod(
    @androidx.annotation.StringRes val labelRes: Int,
    val icon: ImageVector,
) {
    Adb(R.string.fp_tab_adb, Icons.Rounded.Usb),
    Lan(R.string.fp_tab_lan, Icons.Rounded.Wifi),
    Share(R.string.fp_tab_share, Icons.Rounded.Share),
}

@Composable
fun FairPlayGuideScreen(
    graph: AppGraph,
    afterLogin: Boolean,
    onDone: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val account by graph.session.account.collectAsState()
    val authorization by graph.session.authorization.collectAsState()
    val keyMakerState by graph.iphoneKeyMaker.state.collectAsState()

    var method by rememberSaveable { mutableStateOf(TransferMethod.Adb) }
    var showTips by rememberSaveable { mutableStateOf(false) }
    var makingIPhoneKey by rememberSaveable { mutableStateOf(false) }
    val canMakeIPhoneKey = remember { IPhoneKeyMaker.available(context) }
    var prepared by remember { mutableStateOf<PreparedCliFiles?>(null) }
    var prepareError by remember { mutableStateOf<String?>(null) }
    var busy by remember { mutableStateOf(false) }
    var autoImportedMessage by remember { mutableStateOf<String?>(null) }
    var importError by remember { mutableStateOf<String?>(null) }
    var exportedPublicPath by remember { mutableStateOf<String?>(null) }
    var lanInfo by remember { mutableStateOf<LanServerInfo?>(null) }
    var lanError by remember { mutableStateOf<String?>(null) }
    var watcherRef by remember { mutableStateOf<FpauthInboxWatcher?>(null) }
    var lanServerRef by remember { mutableStateOf<FpauthLanServer?>(null) }

    val adbCommands = remember(context) { FpauthCliBundle.buildAdbCommands(context) }

    suspend fun performImportFile(file: File, sourceLabel: String, deleteAfter: Boolean): Result<String> {
        busy = true
        importError = null
        return try {
            val bytes = FairPlayImporter.importFromFile(context, graph, file, deleteSourceOnSuccess = deleteAfter)
            val msg = context.getString(R.string.fp_imported_via, sourceLabel, formatBytes(bytes))
            autoImportedMessage = msg
            withContext(Dispatchers.Main) { context.toast(msg) }
            Result.success(msg)
        } catch (e: EngineException) {
            val err = ErrorFormatter.format(context, e).summary
            importError = err
            withContext(Dispatchers.Main) { context.toast(context.getString(R.string.fp_import_failed, err)) }
            Result.failure(IllegalArgumentException(err))
        } catch (e: Exception) {
            val err = e.message ?: e.toString()
            importError = err
            withContext(Dispatchers.Main) { context.toast(context.getString(R.string.fp_import_failed, err)) }
            Result.failure(e)
        } finally {
            busy = false
        }
    }

    LaunchedEffect(Unit) {
        graph.session.refreshAuthorization()
        runCatching {
            withContext(Dispatchers.IO) { FpauthCliBundle.prepareToolFiles(context) }
        }.onSuccess {
            prepared = it
            prepareError = null
        }.onFailure {
            prepareError = it.message ?: it.toString()
        }
    }

    DisposableEffect(prepared) {
        val dir = prepared?.adbDirectory
        if (dir == null) {
            onDispose { }
        } else {
            val watcher = FpauthInboxWatcher(dir, scope) { detectedFile ->
                performImportFile(detectedFile, context.getString(R.string.fp_source_adb), deleteAfter = true)
            }
            watcherRef = watcher
            watcher.start()
            onDispose {
                watcher.stop()
                if (watcherRef === watcher) watcherRef = null
            }
        }
    }

    fun startLanServer(files: PreparedCliFiles) {
        lanServerRef?.stop()
        val server = FpauthLanServer(
            toolFile = files.internalFile,
            stagingDir = File(context.cacheDir, "fpauth-lan"),
            scope = scope,
            isAuthorized = { graph.session.authorization.value.available },
            onUpload = { staged ->
                performImportFile(staged, context.getString(R.string.fp_source_lan), deleteAfter = false)
            },
        )
        lanServerRef = server
        runCatching { server.start() }
            .onSuccess {
                lanInfo = it
                lanError = null
            }
            .onFailure {
                lanError = it.message ?: it.toString()
            }
    }

    DisposableEffect(method, prepared) {
        val files = prepared
        if (method != TransferMethod.Lan || files == null) {
            lanServerRef?.stop()
            lanServerRef = null
            lanInfo = null
            lanError = null
            onDispose { }
        } else {
            startLanServer(files)
            onDispose {
                lanServerRef?.stop()
                lanServerRef = null
            }
        }
    }

    val documentPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        busy = true
        importError = null
        scope.launch {
            try {
                val bytes = FairPlayImporter.importFromUri(context, graph, uri)
                val msg = context.getString(R.string.fp_imported, formatBytes(bytes))
                autoImportedMessage = msg
                context.toast(msg)
            } catch (e: EngineException) {
                val err = ErrorFormatter.format(context, e).summary
                importError = err
                context.toast(context.getString(R.string.fp_import_failed, err))
            } catch (e: Exception) {
                val err = e.message ?: e.toString()
                importError = err
                context.toast(context.getString(R.string.fp_import_failed, err))
            } finally {
                busy = false
            }
        }
    }

    fun shareToolToMac() {
        val file = prepared?.internalFile
        if (file == null || !file.isFile) {
            context.toast(context.getString(R.string.fp_share_not_ready))
            return
        }
        runCatching {
            val uri = FileProvider.getUriForFile(context, "${context.packageName}.files", file)
            val intent = Intent(Intent.ACTION_SEND).apply {
                type = "application/octet-stream"
                putExtra(Intent.EXTRA_STREAM, uri)
                putExtra(Intent.EXTRA_SUBJECT, FpauthCliBundle.BINARY_NAME)
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            }
            context.startActivity(
                Intent.createChooser(intent, context.getString(R.string.fp_share_chooser, FpauthCliBundle.BINARY_NAME)),
            )
        }.onFailure {
            context.toast(context.getString(R.string.fp_share_failed, it.message ?: ""))
        }
    }

    Column(
        Modifier
            .fillMaxSize()
            .background(MaterialTheme.colorScheme.background)
            .safeDrawingPadding(),
    ) {
        if (!afterLogin) {
            TopBar(
                title = stringResource(R.string.fp_title),
                subtitle = account?.email?.takeIf { it.isNotBlank() },
                onBack = onDone,
            )
        } else {
            Row(
                Modifier
                    .fillMaxWidth()
                    .padding(start = 20.dp, end = 12.dp, top = 12.dp, bottom = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                IconBadge(Icons.Rounded.Key, size = 34.dp)
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Text(stringResource(R.string.fp_title), style = MaterialTheme.typography.titleLarge)
                    account?.email?.takeIf { it.isNotBlank() }?.let { email ->
                        Text(
                            email,
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                }
                TextButton(onClick = onDone) {
                    Text(
                        stringResource(if (authorization.available) R.string.fp_enter_home else R.string.fp_skip),
                        color = MaterialTheme.colorScheme.primary,
                    )
                }
            }
        }

        Column(
            Modifier
                .weight(1f)
                .verticalScroll(rememberScrollState())
                .padding(bottom = 24.dp),
        ) {
            // Compact authorization status banner
            StatusBanner(
                authorized = authorization.available,
                authBytes = authorization.bytes,
                autoImportedMessage = autoImportedMessage,
                preparing = prepared == null && prepareError == null,
                busy = busy,
                error = importError ?: prepareError?.let { stringResource(R.string.fp_prepare_failed, it) },
                doneLabel = stringResource(if (afterLogin) R.string.fp_enter_home else R.string.fp_done),
                onDone = onDone,
            )

            Spacer(Modifier.height(6.dp))

            // 3-tab Mac file transfer method bar
            TransferTabBar(
                selected = method,
                onSelect = { method = it },
                modifier = Modifier.padding(horizontal = 16.dp, vertical = 4.dp),
            )

            Spacer(Modifier.height(4.dp))

            // Selected tab content
            when (method) {
                TransferMethod.Adb -> AdbTabContent(
                    adbCommands = adbCommands,
                    onCopy = { label, text -> context.copyText(label, text) },
                    onScanNow = {
                        watcherRef?.triggerManualScan()
                        context.toast(context.getString(R.string.fp_adb_scanning))
                    },
                )

                TransferMethod.Lan -> LanTabContent(
                    lanInfo = lanInfo,
                    lanError = lanError,
                    onCopy = { label, text -> context.copyText(label, text) },
                    onRestartServer = { prepared?.let(::startLanServer) },
                )

                TransferMethod.Share -> ShareTabContent(
                    exportedPublicPath = exportedPublicPath,
                    busy = busy,
                    onShareTool = ::shareToolToMac,
                    onExportDownloads = {
                        scope.launch {
                            runCatching {
                                withContext(Dispatchers.IO) { FpauthCliBundle.exportToPublicDownloads(context) }
                            }.onSuccess { path ->
                                exportedPublicPath = path
                                context.toast(context.getString(R.string.fp_share_saved, path))
                            }.onFailure {
                                context.toast(context.getString(R.string.fp_share_save_failed, it.message ?: ""))
                            }
                        }
                    },
                    onCopy = { label, text -> context.copyText(label, text) },
                    onPickFpauth = { documentPicker.launch(arrayOf("*/*")) },
                )
            }

            // No-Mac alternative: jailbroken iPhone key maker
            if (canMakeIPhoneKey) {
                SectionCard {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        IconBadge(Icons.Rounded.PhoneIphone, size = 34.dp)
                        Spacer(Modifier.width(12.dp))
                        Column(Modifier.weight(1f)) {
                            Text(
                                stringResource(R.string.fp_iphone_card_title),
                                style = MaterialTheme.typography.titleSmall,
                            )
                            Text(
                                stringResource(R.string.fp_iphone_card_body),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                modifier = Modifier.padding(top = 2.dp),
                            )
                        }
                    }
                    Spacer(Modifier.height(10.dp))
                    SoftButton(
                        text = stringResource(
                            if (keyMakerState.running) R.string.fp_iphone_card_running else R.string.fp_iphone_card_button,
                        ),
                        onClick = {
                            if (keyMakerState.running || account != null) {
                                makingIPhoneKey = true
                            } else {
                                context.toast(context.getString(R.string.toast_need_login))
                            }
                        },
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            }

            // Collapsible concise tips card
            SectionCard {
                Column(Modifier.animateContentSize()) {
                    Row(
                        Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(8.dp))
                            .clickable { showTips = !showTips }
                            .padding(vertical = 2.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Icon(
                            Icons.Rounded.Info,
                            null,
                            tint = MaterialTheme.colorScheme.primary,
                            modifier = Modifier.size(18.dp),
                        )
                        Spacer(Modifier.width(8.dp))
                        Text(
                            stringResource(R.string.fp_tips_title),
                            style = MaterialTheme.typography.titleSmall,
                            modifier = Modifier.weight(1f),
                        )
                        Icon(
                            if (showTips) Icons.Rounded.KeyboardArrowUp else Icons.Rounded.KeyboardArrowDown,
                            null,
                            tint = MaterialTheme.colorScheme.onSurfaceVariant,
                            modifier = Modifier.size(20.dp),
                        )
                    }
                    AnimatedVisibility(showTips) {
                        Text(
                            stringResource(R.string.fp_tips_body),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            lineHeight = 20.sp,
                            modifier = Modifier.padding(top = 10.dp),
                        )
                    }
                }
            }

            if (method != TransferMethod.Share) {
                Box(
                    Modifier
                        .fillMaxWidth()
                        .padding(top = 4.dp),
                    contentAlignment = Alignment.Center,
                ) {
                    TextButton(
                        onClick = { documentPicker.launch(arrayOf("*/*")) },
                        enabled = !busy,
                    ) {
                        Icon(Icons.Rounded.FolderOpen, null, Modifier.size(16.dp))
                        Spacer(Modifier.width(6.dp))
                        Text(stringResource(R.string.fp_pick_shortcut), style = MaterialTheme.typography.bodySmall)
                    }
                }
            }
        }
    }

    if (makingIPhoneKey) {
        IPhoneKeyDialog(graph, onDismiss = { makingIPhoneKey = false })
    }
}

@Composable
private fun StatusBanner(
    authorized: Boolean,
    authBytes: Long?,
    autoImportedMessage: String?,
    preparing: Boolean,
    busy: Boolean,
    error: String?,
    doneLabel: String,
    onDone: () -> Unit,
) {
    val containerColor = if (authorized) {
        StatusColors.success.copy(alpha = 0.09f)
    } else {
        MaterialTheme.colorScheme.surfaceContainer
    }
    val badgeTint = if (authorized) StatusColors.success else MaterialTheme.colorScheme.primary

    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp, vertical = 6.dp),
        shape = MaterialTheme.shapes.large,
        color = containerColor,
    ) {
        Column(Modifier.padding(14.dp).animateContentSize()) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                IconBadge(
                    icon = if (authorized) Icons.Rounded.CheckCircle else Icons.Rounded.Key,
                    tint = badgeTint,
                    size = 40.dp,
                )
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Text(
                        stringResource(if (authorized) R.string.fp_status_ready else R.string.fp_status_pending),
                        style = MaterialTheme.typography.titleSmall,
                        color = if (authorized) StatusColors.success else MaterialTheme.colorScheme.onSurface,
                    )
                    val subtitle = when {
                        authorized && autoImportedMessage != null -> autoImportedMessage
                        authorized && authBytes != null -> stringResource(R.string.fp_status_ready_sub, formatBytes(authBytes))
                        authorized -> stringResource(R.string.fp_status_ready_sub_plain)
                        preparing -> stringResource(R.string.fp_status_preparing)
                        else -> stringResource(R.string.fp_status_pending_sub)
                    }
                    Text(
                        subtitle,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 2,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                if (busy || preparing) {
                    Spacer(Modifier.width(8.dp))
                    CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp, color = badgeTint)
                } else if (authorized) {
                    Spacer(Modifier.width(8.dp))
                    GetButton(text = doneLabel, onClick = onDone, filled = true)
                }
            }
            AnimatedVisibility(error != null) {
                Surface(
                    shape = MaterialTheme.shapes.small,
                    color = StatusColors.danger.copy(alpha = 0.08f),
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(top = 10.dp),
                ) {
                    Text(
                        error.orEmpty(),
                        style = MaterialTheme.typography.bodySmall,
                        color = StatusColors.danger,
                        modifier = Modifier.padding(horizontal = 10.dp, vertical = 8.dp),
                    )
                }
            }
        }
    }
}

@Composable
private fun TransferTabBar(
    selected: TransferMethod,
    onSelect: (TransferMethod) -> Unit,
    modifier: Modifier = Modifier,
) {
    Row(
        modifier
            .fillMaxWidth()
            .clip(MaterialTheme.shapes.medium)
            .background(MaterialTheme.colorScheme.surfaceVariant)
            .padding(4.dp),
        horizontalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        TransferMethod.entries.forEach { tab ->
            val isSelected = tab == selected
            val bg by animateColorAsState(
                targetValue = if (isSelected) MaterialTheme.colorScheme.surfaceContainer else Color.Transparent,
                label = "tabBg",
            )
            val fg by animateColorAsState(
                targetValue = if (isSelected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
                label = "tabFg",
            )
            Row(
                Modifier
                    .weight(1f)
                    .height(40.dp)
                    .clip(MaterialTheme.shapes.small)
                    .background(bg)
                    .semantics { this.selected = isSelected }
                    .clickable(role = Role.Tab) { onSelect(tab) }
                    .padding(horizontal = 8.dp),
                horizontalArrangement = Arrangement.Center,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Icon(tab.icon, null, tint = fg, modifier = Modifier.size(16.dp))
                Spacer(Modifier.width(5.dp))
                Text(
                    stringResource(tab.labelRes),
                    color = fg,
                    fontSize = 13.sp,
                    fontWeight = if (isSelected) FontWeight.SemiBold else FontWeight.Medium,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}

@Composable
private fun AdbTabContent(
    adbCommands: AdbStepCommands,
    onCopy: (label: String, text: String) -> Unit,
    onScanNow: () -> Unit,
) {
    var showSteps by rememberSaveable { mutableStateOf(false) }
    val oneLinerLabel = stringResource(R.string.fp_copied_command)
    val step1Label = stringResource(R.string.fp_copied_step, 1)
    val step2Label = stringResource(R.string.fp_copied_step, 2)
    val step3Label = stringResource(R.string.fp_copied_step, 3)

    SectionCard {
        Column(Modifier.animateContentSize()) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    stringResource(R.string.fp_adb_title),
                    style = MaterialTheme.typography.titleMedium,
                    modifier = Modifier.weight(1f),
                )
                Surface(
                    color = StatusColors.success.copy(alpha = 0.12f),
                    shape = CircleShape,
                ) {
                    Row(
                        Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Box(
                            Modifier
                                .size(6.dp)
                                .clip(CircleShape)
                                .background(StatusColors.success),
                        )
                        Spacer(Modifier.width(5.dp))
                        Text(
                            stringResource(R.string.fp_adb_listening),
                            color = StatusColors.success,
                            fontSize = 11.sp,
                            fontWeight = FontWeight.Medium,
                        )
                    }
                }
                IconButton(onClick = onScanNow, modifier = Modifier.size(34.dp)) {
                    Icon(
                        Icons.Rounded.Refresh,
                        contentDescription = stringResource(R.string.fp_adb_scan_desc),
                        tint = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.size(18.dp),
                    )
                }
            }
            Spacer(Modifier.height(4.dp))
            Text(
                stringResource(R.string.fp_adb_desc),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Spacer(Modifier.height(10.dp))
            CommandBox(
                command = adbCommands.oneLiner,
                onCopy = { onCopy(oneLinerLabel, adbCommands.oneLiner) },
            )
            Spacer(Modifier.height(10.dp))
            Row(
                Modifier
                    .clip(RoundedCornerShape(8.dp))
                    .clickable { showSteps = !showSteps }
                    .padding(vertical = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    stringResource(if (showSteps) R.string.fp_adb_steps_hide else R.string.fp_adb_steps_show),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.primary,
                    fontWeight = FontWeight.Medium,
                )
                Spacer(Modifier.width(2.dp))
                Icon(
                    if (showSteps) Icons.Rounded.KeyboardArrowUp else Icons.Rounded.KeyboardArrowDown,
                    null,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(16.dp),
                )
            }
            AnimatedVisibility(showSteps) {
                Column(Modifier.padding(top = 8.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    Column {
                        StepTitle(1, stringResource(R.string.fp_adb_step1))
                        CommandBox(adbCommands.pullCommand) { onCopy(step1Label, adbCommands.pullCommand) }
                    }
                    Column {
                        StepTitle(2, stringResource(R.string.fp_adb_step2))
                        CommandBox(adbCommands.generateCommand) { onCopy(step2Label, adbCommands.generateCommand) }
                    }
                    Column {
                        StepTitle(3, stringResource(R.string.fp_adb_step3))
                        CommandBox(adbCommands.pushCommand) { onCopy(step3Label, adbCommands.pushCommand) }
                    }
                }
            }
        }
    }
}

@Composable
private fun LanTabContent(
    lanInfo: LanServerInfo?,
    lanError: String?,
    onCopy: (label: String, text: String) -> Unit,
    onRestartServer: () -> Unit,
) {
    val urlLabel = stringResource(R.string.fp_copied_url)
    val cmdLabel = stringResource(R.string.fp_copied_command)

    SectionCard {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                stringResource(R.string.fp_lan_title),
                style = MaterialTheme.typography.titleMedium,
                modifier = Modifier.weight(1f),
            )
            if (lanInfo != null) {
                StatusPill(
                    stringResource(if (lanInfo.lanIp != null) R.string.fp_lan_running else R.string.fp_lan_no_wifi),
                    if (lanInfo.lanIp != null) StatusColors.success else StatusColors.warning,
                )
            }
            IconButton(onClick = onRestartServer, modifier = Modifier.size(34.dp)) {
                Icon(
                    Icons.Rounded.Refresh,
                    contentDescription = stringResource(R.string.fp_lan_refresh_desc),
                    tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.size(18.dp),
                )
            }
        }

        when {
            lanError != null -> {
                Spacer(Modifier.height(8.dp))
                Text(
                    stringResource(R.string.fp_lan_failed, lanError),
                    color = StatusColors.danger,
                    style = MaterialTheme.typography.bodySmall,
                )
                Spacer(Modifier.height(10.dp))
                SoftButton(stringResource(R.string.action_retry), onClick = onRestartServer, height = 38.dp)
            }

            lanInfo == null -> {
                Spacer(Modifier.height(12.dp))
                Row(verticalAlignment = Alignment.CenterVertically) {
                    CircularProgressIndicator(Modifier.size(16.dp), strokeWidth = 2.dp)
                    Spacer(Modifier.width(8.dp))
                    Text(
                        stringResource(R.string.fp_lan_starting),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }

            else -> {
                Spacer(Modifier.height(4.dp))
                Text(
                    stringResource(R.string.fp_lan_desc),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(12.dp))
                Text(
                    stringResource(R.string.fp_lan_browser_label),
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(6.dp))
                CommandBox(lanInfo.primaryUrl) { onCopy(urlLabel, lanInfo.primaryUrl) }
                Spacer(Modifier.height(12.dp))
                Text(
                    stringResource(R.string.fp_lan_terminal_label),
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(6.dp))
                val oneLiner = remember(lanInfo.primaryUrl) { FpauthCliBundle.buildLanOneLiner(lanInfo.primaryUrl) }
                CommandBox(oneLiner) { onCopy(cmdLabel, oneLiner) }
                Spacer(Modifier.height(10.dp))
                Text(
                    stringResource(R.string.fp_lan_usb_tip, lanInfo.port, lanInfo.usbForwardUrl),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.outline,
                )
            }
        }
    }
}

@Composable
private fun ShareTabContent(
    exportedPublicPath: String?,
    busy: Boolean,
    onShareTool: () -> Unit,
    onExportDownloads: () -> Unit,
    onCopy: (label: String, text: String) -> Unit,
    onPickFpauth: () -> Unit,
) {
    val cmdLabel = stringResource(R.string.fp_copied_command)
    val manualCmd = remember { FpauthCliBundle.buildManualMacCommand() }

    SectionCard {
        // Step 1
        StepTitle(1, stringResource(R.string.fp_share_step1))
        Text(
            stringResource(R.string.fp_share_step1_desc),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Spacer(Modifier.height(10.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            SoftButton(
                stringResource(R.string.fp_share_btn),
                onClick = onShareTool,
                icon = Icons.Rounded.Share,
                modifier = Modifier.weight(1f),
                height = 40.dp,
            )
            SoftButton(
                stringResource(R.string.fp_share_save_btn),
                onClick = onExportDownloads,
                icon = Icons.Rounded.SaveAlt,
                modifier = Modifier.weight(1f),
                height = 40.dp,
            )
        }
        exportedPublicPath?.let { path ->
            Spacer(Modifier.height(6.dp))
            Text(
                stringResource(R.string.fp_share_saved, path),
                style = MaterialTheme.typography.bodySmall,
                color = StatusColors.success,
            )
        }

        Spacer(Modifier.height(18.dp))

        // Step 2
        StepTitle(2, stringResource(R.string.fp_share_step2))
        Text(
            stringResource(R.string.fp_share_step2_desc),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Spacer(Modifier.height(8.dp))
        CommandBox(manualCmd) { onCopy(cmdLabel, manualCmd) }

        Spacer(Modifier.height(18.dp))

        // Step 3
        StepTitle(3, stringResource(R.string.fp_share_step3))
        Text(
            stringResource(R.string.fp_share_step3_desc),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Spacer(Modifier.height(10.dp))
        PrimaryButton(
            text = stringResource(R.string.fp_pick_btn),
            onClick = onPickFpauth,
            enabled = !busy,
            icon = Icons.Rounded.FolderOpen,
        )
    }
}

@Composable
private fun StepTitle(number: Int, title: String) {
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(bottom = 4.dp)) {
        Box(
            Modifier
                .size(20.dp)
                .clip(CircleShape)
                .background(MaterialTheme.colorScheme.primaryContainer),
            contentAlignment = Alignment.Center,
        ) {
            Text(
                "$number",
                fontSize = 11.sp,
                fontWeight = FontWeight.Bold,
                color = MaterialTheme.colorScheme.onPrimaryContainer,
            )
        }
        Spacer(Modifier.width(8.dp))
        Text(title, style = MaterialTheme.typography.titleSmall)
    }
}

@Composable
private fun CommandBox(command: String, onCopy: () -> Unit) {
    Surface(
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.65f),
        shape = MaterialTheme.shapes.small,
        modifier = Modifier.fillMaxWidth(),
    ) {
        Row(
            Modifier.padding(start = 12.dp, end = 8.dp, top = 8.dp, bottom = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                text = command,
                style = MaterialTheme.typography.bodySmall.copy(
                    fontFamily = FontFamily.Monospace,
                    fontSize = 12.sp,
                    lineHeight = 18.sp,
                ),
                color = MaterialTheme.colorScheme.onSurface,
                modifier = Modifier
                    .weight(1f)
                    .horizontalScroll(rememberScrollState()),
                maxLines = 2,
            )
            Spacer(Modifier.width(8.dp))
            Row(
                Modifier
                    .clip(CircleShape)
                    .background(MaterialTheme.colorScheme.primaryContainer)
                    .clickable(onClick = onCopy)
                    .padding(horizontal = 10.dp, vertical = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Icon(
                    Icons.Rounded.ContentCopy,
                    contentDescription = stringResource(R.string.fp_copy),
                    tint = MaterialTheme.colorScheme.onPrimaryContainer,
                    modifier = Modifier.size(14.dp),
                )
                Spacer(Modifier.width(4.dp))
                Text(
                    stringResource(R.string.fp_copy),
                    fontSize = 12.sp,
                    fontWeight = FontWeight.SemiBold,
                    color = MaterialTheme.colorScheme.onPrimaryContainer,
                )
            }
        }
    }
}
