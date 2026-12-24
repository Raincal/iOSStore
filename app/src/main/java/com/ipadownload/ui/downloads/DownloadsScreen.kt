package com.ipadownload.ui.downloads

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import android.content.Context
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.layout.Arrangement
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
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Delete
import androidx.compose.material.icons.rounded.FileDownload
import androidx.compose.material.icons.rounded.FileOpen
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.MoreHoriz
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.SaveAlt
import androidx.compose.material.icons.rounded.Share
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.ipadownload.core.ErrorFormatter
import com.ipadownload.core.UserError
import com.ipadownload.download.DecryptState
import com.ipadownload.download.DownloadTask
import com.ipadownload.download.TaskStatus
import com.ipadownload.download.formatBytes
import com.ipadownload.ui.components.stageLabel
import com.ipadownload.idroid.IDroid
import com.ipadownload.ui.Actions
import com.ipadownload.ui.Routes
import com.ipadownload.ui.components.AppIcon
import com.ipadownload.ui.components.EmptyState
import com.ipadownload.ui.components.GetButton
import com.ipadownload.ui.components.PageHeader
import com.ipadownload.ui.components.ParallelDownloadsDialog
import com.ipadownload.ui.components.SoftButton
import com.ipadownload.ui.components.StatusPill
import com.ipadownload.ui.components.toast
import com.ipadownload.ui.theme.StatusColors
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

@Composable
fun DownloadsScreen(actions: Actions) {
    val tasks by actions.graph.downloads.tasks.collectAsState()
    val authorization by actions.graph.session.authorization.collectAsState()
    val account by actions.graph.session.account.collectAsState()
    val maxConcurrent by actions.graph.settings.maxConcurrentDownloads.collectAsState()
    val context = LocalContext.current
    val idroid = remember { IDroid.info(context) }
    var pendingSave by remember { mutableStateOf<File?>(null) }
    var confirmDelete by remember { mutableStateOf<DownloadTask?>(null) }
    var confirmEncrypted by remember { mutableStateOf<DownloadTask?>(null) }
    var pickingConcurrency by remember { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    val saver = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        val source = pendingSave
        pendingSave = null
        if (uri != null && source != null) {
            scope.launch {
                val ok = withContext(Dispatchers.IO) { copyTo(context, source, uri) }
                context.toast(if (ok) context.getString(R.string.downloads_saved, source.name) else context.getString(R.string.downloads_save_failed))
            }
        }
    }

    fun install(task: DownloadTask) {
        val file = task.installableFile
        when {
            !IDroid.info(context).installed -> {
                context.toast(context.getString(R.string.downloads_idroid_missing_opening))
                IDroid.openReleases(context)
            }
            file == null && task.originalFile != null -> confirmEncrypted = task
            file != null -> runCatching { IDroid.install(context, file, task.name) }
                .onFailure { context.toast(it.message ?: context.getString(R.string.downloads_cant_open_idroid)) }
        }
    }

    var importing by remember { mutableStateOf(false) }
    val importer = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            importing = true
            scope.launch {
                runCatching { actions.graph.downloads.importLocal(uri) }
                    .onSuccess { context.toast(context.getString(R.string.downloads_imported, it.name)) }
                    .onFailure { context.toast(context.getString(R.string.downloads_import_failed, it.message ?: "")) }
                importing = false
            }
        }
    }

    Column(Modifier.fillMaxSize()) {
        val activeRunning = tasks.count { it.status == TaskStatus.Running || it.decryptState == DecryptState.Running }
        val queued = tasks.count { it.status == TaskStatus.Queued }
        PageHeader(
            stringResource(R.string.downloads_title),
            subtitle = when {
                tasks.isEmpty() -> null
                activeRunning > 0 && queued > 0 -> stringResource(R.string.downloads_running_and_queued, activeRunning, queued, tasks.size)
                activeRunning + queued > 0 -> stringResource(R.string.downloads_running, activeRunning + queued, tasks.size)
                else -> stringResource(R.string.downloads_count, tasks.size)
            },
        ) {
            SoftButton(
                if (importing) stringResource(R.string.downloads_importing) else stringResource(R.string.downloads_import),
                onClick = { importer.launch(arrayOf("*/*")) },
                icon = Icons.Rounded.FileOpen,
                enabled = !importing,
                height = 36.dp,
            )
        }
        Row(
            Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState())
                .padding(horizontal = 20.dp, vertical = 2.dp),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            if (idroid.installed) StatusPill(stringResource(R.string.downloads_idroid_installed), StatusColors.success)
            else StatusPill(stringResource(R.string.downloads_idroid_missing), StatusColors.warning)
            if (authorization.available) StatusPill(stringResource(R.string.downloads_auth_imported), StatusColors.success)
            else StatusPill(stringResource(R.string.downloads_auth_missing), MaterialTheme.colorScheme.onSurfaceVariant)
            StatusPill(
                stringResource(R.string.downloads_parallel_pill, maxConcurrent),
                MaterialTheme.colorScheme.primary,
                onClick = { pickingConcurrency = true },
            )
        }
        if (tasks.isEmpty()) {
            EmptyState(
                stringResource(R.string.downloads_empty),
                Icons.Rounded.FileDownload,
                title = stringResource(R.string.downloads_empty_title),
            ) {
                SoftButton(stringResource(R.string.downloads_go_discover), onClick = { actions.openTab(Routes.Home) }, modifier = Modifier.width(160.dp))
            }
            return@Column
        }
        LazyColumn(Modifier.padding(top = 6.dp)) {
            items(tasks, key = { it.id }) { task ->
                TaskCard(
                    task = task,
                    accountCountry = account?.country,
                    onOpen = { if (task.appId > 0) actions.openApp(task.appId) },
                    onCancel = { actions.graph.downloads.cancel(task.id) },
                    onRetry = { actions.graph.downloads.retry(task.id) },
                    onRedownload = { actions.graph.downloads.redownload(task.id) },
                    onInstall = { install(task) },
                    onDecrypt = {
                        if (!authorization.available) {
                            context.toast(context.getString(R.string.downloads_need_auth))
                            actions.nav.navigate(Routes.FairPlayGuide)
                        } else {
                            actions.graph.downloads.decrypt(task.id)
                        }
                    },
                    onShare = { file -> IDroid.share(context, file) },
                    onSave = { file -> pendingSave = file; saver.launch(file.name) },
                    onDelete = { confirmDelete = task },
                )
            }
            item { Spacer(Modifier.height(24.dp)) }
        }
    }

    confirmDelete?.let { task ->
        AlertDialog(
            onDismissRequest = { confirmDelete = null },
            title = { Text(stringResource(R.string.downloads_delete_title, task.name)) },
            text = { Text(stringResource(R.string.downloads_delete_text)) },
            confirmButton = {
                TextButton(onClick = { actions.graph.downloads.remove(task.id, deleteFiles = true); confirmDelete = null }) {
                    Text(stringResource(R.string.downloads_delete_file), color = StatusColors.danger)
                }
            },
            dismissButton = {
                TextButton(onClick = { actions.graph.downloads.remove(task.id, deleteFiles = false); confirmDelete = null }) {
                    Text(stringResource(R.string.downloads_delete_record))
                }
            },
            containerColor = MaterialTheme.colorScheme.surfaceContainer,
        )
    }
    confirmEncrypted?.let { task ->
        AlertDialog(
            onDismissRequest = { confirmEncrypted = null },
            title = { Text(stringResource(R.string.downloads_encrypted_title)) },
            text = {
                Text(stringResource(R.string.downloads_encrypted_text))
            },
            confirmButton = {
                TextButton(onClick = {
                    task.originalFile?.let {
                        runCatching { IDroid.install(context, it, task.name) }
                            .onFailure { error -> context.toast(error.message ?: context.getString(R.string.downloads_cant_open_idroid)) }
                    }
                    confirmEncrypted = null
                }) { Text(stringResource(R.string.downloads_send_anyway)) }
            },
            dismissButton = { TextButton(onClick = { confirmEncrypted = null }) { Text(stringResource(R.string.action_cancel)) } },
            containerColor = MaterialTheme.colorScheme.surfaceContainer,
        )
    }
    if (pickingConcurrency) {
        ParallelDownloadsDialog(
            current = maxConcurrent,
            onDismiss = { pickingConcurrency = false },
            onPick = {
                actions.graph.settings.setMaxConcurrentDownloads(it)
                pickingConcurrency = false
            },
        )
    }
}

private data class StatusLine(val text: String, val color: Color)

@Composable
private fun statusOf(task: DownloadTask, formattedError: UserError?): StatusLine {
    val muted = MaterialTheme.colorScheme.onSurfaceVariant
    val primary = MaterialTheme.colorScheme.primary
    return when (task.status) {
        TaskStatus.Queued -> StatusLine(stringResource(R.string.status_queued), muted)
        TaskStatus.Running -> {
            val progress = task.progress
            val text = when {
                task.stage == "Downloading" && task.total > 0 ->
                    stringResource(R.string.status_downloading, ((progress ?: 0f) * 100).toInt(), formatBytes(task.completed), formatBytes(task.total))
                else -> stageLabel(task.stage).ifBlank { stringResource(R.string.status_in_progress) } + if (task.total > 0) " · ${task.completed}/${task.total}" else ""
            }
            StatusLine(text, primary)
        }
        TaskStatus.Failed -> StatusLine(
            formattedError?.let { stringResource(R.string.status_failed_reason, it.headline) }
                ?: stringResource(R.string.status_failed),
            StatusColors.danger,
        )
        TaskStatus.Cancelled -> StatusLine(stringResource(R.string.status_cancelled), muted)
        TaskStatus.Completed -> when (task.decryptState) {
            DecryptState.Decrypted -> StatusLine(stringResource(R.string.status_decrypted_ready), StatusColors.success)
            DecryptState.NotEncrypted -> StatusLine(stringResource(R.string.status_not_encrypted_ready), StatusColors.success)
            DecryptState.Running -> StatusLine(
                if (task.stage == "DecryptQueued") stringResource(R.string.stage_decrypt_queued)
                else stringResource(R.string.status_decrypting),
                primary,
            )
            DecryptState.NoAuthorization -> StatusLine(stringResource(R.string.status_downloaded_no_auth), StatusColors.warning)
            DecryptState.Disabled -> StatusLine(stringResource(R.string.status_downloaded_auto_off), StatusColors.warning)
            DecryptState.Failed -> StatusLine(stringResource(R.string.status_decrypt_failed), StatusColors.danger)
            DecryptState.Pending -> if (task.encrypted == true) {
                StatusLine(stringResource(R.string.status_downloaded_encrypted), StatusColors.warning)
            } else {
                StatusLine(stringResource(R.string.status_downloaded), StatusColors.success)
            }
        }
    }
}

@Composable
private fun TaskCard(
    task: DownloadTask,
    accountCountry: String?,
    onOpen: () -> Unit,
    onCancel: () -> Unit,
    onRetry: () -> Unit,
    onRedownload: () -> Unit,
    onInstall: () -> Unit,
    onDecrypt: () -> Unit,
    onShare: (File) -> Unit,
    onSave: (File) -> Unit,
    onDelete: () -> Unit,
) {
    val context = LocalContext.current
    var menu by remember { mutableStateOf(false) }
    val formattedError = remember(task.id, task.status, task.errorKind, task.error, task.errorDetail, accountCountry) {
        if (task.status == TaskStatus.Failed && (!task.error.isNullOrBlank() || !task.errorDetail.isNullOrBlank())) {
            ErrorFormatter.format(context, task, accountCountry)
        } else {
            null
        }
    }
    val status = statusOf(task, formattedError)
    val missingSinf = task.status == TaskStatus.Completed &&
        task.decryptState == DecryptState.Failed &&
        ErrorFormatter.isMissingSinfMessage(task.decryptMessage)
    val canRedownload = task.status == TaskStatus.Completed &&
        task.appId > 0 &&
        task.decryptState == DecryptState.Failed
    val canDecrypt = task.status == TaskStatus.Completed && task.encrypted != false && !missingSinf &&
        task.decryptState in setOf(DecryptState.NoAuthorization, DecryptState.Failed, DecryptState.Disabled, DecryptState.Pending)
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp, vertical = 5.dp),
        shape = MaterialTheme.shapes.large,
        color = MaterialTheme.colorScheme.surfaceContainer,
    ) {
        Column(Modifier.padding(start = 14.dp, end = 4.dp, top = 14.dp, bottom = 12.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                val detailDesc = stringResource(R.string.downloads_detail_desc, task.name)
                AppIcon(
                    task.icon,
                    52.dp,
                    if (task.appId > 0) {
                        Modifier
                            .clickable(onClick = onOpen)
                            .semantics { contentDescription = detailDesc }
                    } else {
                        Modifier
                    },
                )
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Text(task.name, style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    Text(
                        task.bundleId,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    Text(
                        listOfNotNull(
                            task.version.takeIf { it.isNotBlank() }?.let { "v$it" },
                            task.ipaBytes.takeIf { it > 0 }?.let(::formatBytes),
                            SimpleDateFormat("MM-dd HH:mm", Locale.getDefault()).format(Date(task.createdAt)),
                        ).joinToString(" · "),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.outline,
                        maxLines = 1,
                    )
                }
                Spacer(Modifier.width(8.dp))
                when (task.status) {
                    TaskStatus.Queued, TaskStatus.Running ->
                        GetButton(stringResource(R.string.action_cancel), onClick = onCancel, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    TaskStatus.Failed, TaskStatus.Cancelled -> GetButton(stringResource(R.string.action_retry), onClick = onRetry)
                    TaskStatus.Completed ->
                        GetButton(stringResource(R.string.action_install), onClick = onInstall, filled = true, enabled = task.decryptState != DecryptState.Running)
                }
                Box {
                    IconButton(onClick = { menu = true }) {
                        Icon(Icons.Rounded.MoreHoriz, stringResource(R.string.action_more), tint = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    DropdownMenu(
                        expanded = menu,
                        onDismissRequest = { menu = false },
                        containerColor = MaterialTheme.colorScheme.surfaceContainer,
                    ) {
                        if (task.appId > 0) {
                            DropdownMenuItem(
                                text = { Text(stringResource(R.string.downloads_app_detail)) },
                                leadingIcon = { Icon(Icons.Rounded.Info, null) },
                                onClick = { menu = false; onOpen() },
                            )
                        }
                        if (canRedownload) {
                            DropdownMenuItem(
                                text = { Text(stringResource(R.string.downloads_redownload)) },
                                leadingIcon = { Icon(Icons.Rounded.Refresh, null) },
                                onClick = { menu = false; onRedownload() },
                            )
                        }
                        val decrypted = task.decryptedPath?.let(::File)?.takeIf { it.isFile }
                        decrypted?.let { file ->
                            DropdownMenuItem(text = { Text(stringResource(R.string.downloads_share_decrypted)) }, leadingIcon = { Icon(Icons.Rounded.Share, null) }, onClick = { menu = false; onShare(file) })
                            DropdownMenuItem(text = { Text(stringResource(R.string.downloads_save_decrypted)) }, leadingIcon = { Icon(Icons.Rounded.SaveAlt, null) }, onClick = { menu = false; onSave(file) })
                        }
                        task.originalFile?.let { file ->
                            val shareText = if (decrypted != null) R.string.downloads_share_original else R.string.downloads_share_ipa
                            val saveText = if (decrypted != null) R.string.downloads_save_original else R.string.downloads_save_ipa
                            DropdownMenuItem(text = { Text(stringResource(shareText)) }, leadingIcon = { Icon(Icons.Rounded.Share, null) }, onClick = { menu = false; onShare(file) })
                            DropdownMenuItem(text = { Text(stringResource(saveText)) }, leadingIcon = { Icon(Icons.Rounded.SaveAlt, null) }, onClick = { menu = false; onSave(file) })
                        }
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.action_delete), color = StatusColors.danger) },
                            leadingIcon = { Icon(Icons.Rounded.Delete, null, tint = StatusColors.danger) },
                            onClick = { menu = false; onDelete() },
                        )
                    }
                }
            }

            Row(
                Modifier.padding(start = 64.dp, top = 8.dp, end = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Box(
                    Modifier
                        .size(7.dp)
                        .clip(CircleShape)
                        .background(status.color),
                )
                Spacer(Modifier.width(7.dp))
                Text(
                    status.text,
                    style = MaterialTheme.typography.bodySmall,
                    color = status.color,
                    fontWeight = FontWeight.Medium,
                    modifier = Modifier.weight(1f),
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                if (missingSinf && canRedownload) {
                    Text(
                        stringResource(R.string.downloads_redownload),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.primary,
                        fontWeight = FontWeight.SemiBold,
                        modifier = Modifier
                            .clip(CircleShape)
                            .clickable(onClick = onRedownload)
                            .padding(horizontal = 8.dp, vertical = 4.dp),
                    )
                } else if (canDecrypt) {
                    Text(
                        stringResource(R.string.downloads_decrypt),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.primary,
                        fontWeight = FontWeight.SemiBold,
                        modifier = Modifier
                            .clip(CircleShape)
                            .clickable(onClick = onDecrypt)
                            .padding(horizontal = 8.dp, vertical = 4.dp),
                    )
                }
            }

            if (task.active || task.decryptState == DecryptState.Running) {
                val progress = task.progress
                val barModifier = Modifier
                    .padding(start = 64.dp, top = 8.dp, end = 10.dp)
                    .fillMaxWidth()
                    .height(6.dp)
                    .clip(CircleShape)
                if (progress != null && task.decryptState != DecryptState.Running) {
                    LinearProgressIndicator(
                        progress = { progress },
                        modifier = barModifier,
                        trackColor = MaterialTheme.colorScheme.surfaceVariant,
                        gapSize = 0.dp,
                        drawStopIndicator = {},
                    )
                } else {
                    LinearProgressIndicator(barModifier, trackColor = MaterialTheme.colorScheme.surfaceVariant, gapSize = 0.dp)
                }
            }
            formattedError?.let { err ->
                var showDetail by remember(task.id) { mutableStateOf(false) }
                val extraDetail = err.technicalDetail?.takeIf { !err.reason.contains(it) }
                Surface(
                    shape = MaterialTheme.shapes.small,
                    color = StatusColors.danger.copy(alpha = 0.08f),
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(start = 64.dp, top = 6.dp, end = 10.dp),
                ) {
                    Column(Modifier.padding(horizontal = 10.dp, vertical = 8.dp)) {
                        Text(
                            err.reason,
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurface,
                        )
                        if (extraDetail != null) {
                            Spacer(Modifier.height(4.dp))
                            Text(
                                if (showDetail) stringResource(R.string.downloads_error_detail_hide)
                                else stringResource(R.string.downloads_error_detail_show),
                                style = MaterialTheme.typography.labelMedium,
                                color = StatusColors.danger,
                                modifier = Modifier.clickable { showDetail = !showDetail },
                            )
                            if (showDetail) {
                                Spacer(Modifier.height(2.dp))
                                Text(
                                    extraDetail,
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                                )
                            }
                        }
                    }
                }
            }
            task.decryptMessage?.takeIf { task.status == TaskStatus.Completed }?.let {
                Text(
                    it,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.outline,
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis,
                    modifier = Modifier.padding(start = 64.dp, top = 4.dp, end = 10.dp),
                )
            }
        }
    }
}

private fun copyTo(context: Context, source: File, target: Uri): Boolean = runCatching {
    context.contentResolver.openOutputStream(target)?.use { output ->
        source.inputStream().use { input -> input.copyTo(output, 1 shl 20) }
    } ?: error("cannot open destination")
    true
}.getOrDefault(false)
