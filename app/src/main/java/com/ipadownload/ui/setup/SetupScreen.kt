package com.ipadownload.ui.setup

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.animateContentSize
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.KeyboardArrowDown
import androidx.compose.material.icons.rounded.KeyboardArrowUp
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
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
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import com.ipadownload.IpaApp
import com.ipadownload.core.SetupStep
import com.ipadownload.core.StepState
import com.ipadownload.download.formatBytes
import com.ipadownload.ui.components.BrandLogo
import com.ipadownload.ui.components.PrimaryButton
import com.ipadownload.ui.theme.StatusColors

@Composable
fun SetupScreen(onReady: (signedIn: Boolean) -> Unit) {
    val context = LocalContext.current
    val graph = (context.applicationContext as IpaApp).graph
    val manager = graph.environment
    val state by manager.state.collectAsState()
    var showSteps by rememberSaveable { mutableStateOf(false) }
    LaunchedEffect(Unit) { manager.start() }
    LaunchedEffect(state.ready, state.fullRun) {
        // A cached environment continues automatically; a first run waits for review.
        if (state.ready && !state.fullRun) onReady(graph.session.account.value != null)
    }
    val total = state.steps.size.coerceAtLeast(1)
    val finished = state.steps.count { it.state == StepState.Done || it.state == StepState.Info }
    val fraction by animateFloatAsState(if (state.ready) 1f else finished.toFloat() / total, label = "setup")
    val current = state.steps.firstOrNull { it.state == StepState.Running }

    Column(
        Modifier
            .fillMaxSize()
            .statusBarsPadding()
            .navigationBarsPadding(),
    ) {
        Column(
            Modifier
                .weight(1f)
                .verticalScroll(rememberScrollState())
                .padding(horizontal = 24.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Spacer(Modifier.height(56.dp))
            BrandLogo(80.dp)
            Spacer(Modifier.height(24.dp))
            Text(
                when {
                    state.error != null -> stringResource(R.string.setup_title_failed)
                    state.ready -> stringResource(R.string.setup_title_done)
                    else -> stringResource(R.string.setup_title_preparing)
                },
                style = MaterialTheme.typography.headlineSmall,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(8.dp))
            Text(
                when {
                    state.error != null -> stringResource(R.string.setup_sub_failed)
                    state.ready -> stringResource(R.string.setup_sub_done)
                    else -> stringResource(R.string.setup_sub_preparing)
                },
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(32.dp))

            Surface(shape = MaterialTheme.shapes.large, color = MaterialTheme.colorScheme.surfaceContainer) {
                Column(
                    Modifier
                        .fillMaxWidth()
                        .padding(18.dp)
                        .animateContentSize(),
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(
                            current?.title ?: when {
                                state.ready -> stringResource(R.string.setup_state_done)
                                state.error != null -> stringResource(R.string.setup_state_paused)
                                else -> stringResource(R.string.setup_state_preparing)
                            },
                            style = MaterialTheme.typography.titleSmall,
                            modifier = Modifier.weight(1f),
                            maxLines = 1,
                        )
                        Text(
                            "${(fraction * 100).toInt()}%",
                            style = MaterialTheme.typography.titleSmall,
                            color = MaterialTheme.colorScheme.primary,
                        )
                    }
                    Spacer(Modifier.height(12.dp))
                    LinearProgressIndicator(
                        progress = { fraction },
                        modifier = Modifier
                            .fillMaxWidth()
                            .height(8.dp)
                            .clip(CircleShape),
                        color = if (state.error != null) StatusColors.warning else MaterialTheme.colorScheme.primary,
                        trackColor = MaterialTheme.colorScheme.surfaceVariant,
                        gapSize = 0.dp,
                        drawStopIndicator = {},
                    )
                    if (current?.id == "assets" && state.transferred > 0) {
                        Spacer(Modifier.height(8.dp))
                        Text(
                            stringResource(R.string.setup_downloaded_of, formatBytes(state.transferred), formatBytes(state.assetTotal)),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                    Row(
                        Modifier
                            .fillMaxWidth()
                            .padding(top = 8.dp)
                            .clip(CircleShape)
                            .clickable { showSteps = !showSteps }
                            .padding(vertical = 6.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Text(
                            stringResource(R.string.setup_steps_done, finished, total),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            modifier = Modifier.weight(1f),
                        )
                        Text(
                            if (showSteps) stringResource(R.string.setup_hide_detail) else stringResource(R.string.setup_show_detail),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.primary,
                        )
                        Icon(
                            if (showSteps) Icons.Rounded.KeyboardArrowUp else Icons.Rounded.KeyboardArrowDown,
                            null,
                            tint = MaterialTheme.colorScheme.primary,
                            modifier = Modifier.size(18.dp),
                        )
                    }
                    AnimatedVisibility(showSteps || state.error != null) {
                        Column(Modifier.padding(top = 4.dp)) { state.steps.forEach { StepRow(it) } }
                    }
                }
            }

            AnimatedVisibility(state.error != null) {
                Surface(
                    shape = MaterialTheme.shapes.large,
                    color = StatusColors.danger.copy(alpha = 0.08f),
                    modifier = Modifier.padding(top = 12.dp),
                ) {
                    Column(
                        Modifier
                            .fillMaxWidth()
                            .padding(16.dp),
                    ) {
                        Text(
                            state.error.orEmpty(),
                            color = StatusColors.danger,
                            style = MaterialTheme.typography.bodyMedium,
                            fontWeight = FontWeight.Medium,
                        )
                        state.errorDetail?.let {
                            Spacer(Modifier.height(6.dp))
                            Text(it, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                    }
                }
            }
            Spacer(Modifier.height(24.dp))
        }

        Column(
            Modifier.padding(horizontal = 24.dp, vertical = 16.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            when {
                state.error != null -> PrimaryButton(stringResource(R.string.action_retry), onClick = { manager.start(state.fullRun) })
                state.ready -> PrimaryButton(stringResource(R.string.setup_start), onClick = { onReady(graph.session.account.value != null) })
                else -> PrimaryButton(stringResource(R.string.setup_preparing_button), onClick = {}, loading = true)
            }
            Box(Modifier.height(44.dp), contentAlignment = Alignment.Center) {
                if (state.running) {
                    TextButton(onClick = manager::cancel) { Text(stringResource(R.string.action_cancel), color = MaterialTheme.colorScheme.onSurfaceVariant) }
                }
            }
        }
    }
}

@Composable
private fun StepRow(step: SetupStep) {
    Row(Modifier.padding(vertical = 7.dp), verticalAlignment = Alignment.Top) {
        Box(Modifier.size(20.dp), contentAlignment = Alignment.Center) {
            when (step.state) {
                StepState.Running -> CircularProgressIndicator(
                    Modifier.size(14.dp),
                    strokeWidth = 2.dp,
                    color = MaterialTheme.colorScheme.primary,
                )
                StepState.Done -> Icon(Icons.Rounded.CheckCircle, null, tint = MaterialTheme.colorScheme.primary, modifier = Modifier.size(18.dp))
                StepState.Failed -> Icon(Icons.Rounded.Error, null, tint = StatusColors.danger, modifier = Modifier.size(18.dp))
                StepState.Info -> Icon(Icons.Rounded.Info, null, tint = StatusColors.warning, modifier = Modifier.size(18.dp))
                StepState.Pending -> Box(
                    Modifier
                        .size(10.dp)
                        .clip(CircleShape)
                        .background(MaterialTheme.colorScheme.outlineVariant),
                )
            }
        }
        Spacer(Modifier.width(10.dp))
        Column {
            Text(
                step.title + if (step.optional) stringResource(R.string.setup_optional) else "",
                style = MaterialTheme.typography.bodyMedium,
                fontWeight = if (step.state == StepState.Running) FontWeight.SemiBold else FontWeight.Normal,
                color = if (step.state == StepState.Pending) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.onSurface,
            )
            if (step.detail.isNotBlank()) {
                Text(step.detail, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
    }
}
