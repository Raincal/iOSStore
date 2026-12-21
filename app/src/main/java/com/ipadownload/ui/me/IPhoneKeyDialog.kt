package com.ipadownload.ui.me

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.RadioButtonUnchecked
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.DialogProperties
import com.ipadownload.AppGraph
import com.ipadownload.R
import com.ipadownload.core.IPhoneKeyMaker
import com.ipadownload.ui.theme.StatusColors

/** Asks for the jailbroken iPhone's SSH details and makes the iPhone key from it. */
@Composable
fun IPhoneKeyDialog(graph: AppGraph, onDismiss: () -> Unit) {
    val context = LocalContext.current
    val prefs = remember { context.getSharedPreferences("iphone_key", android.content.Context.MODE_PRIVATE) }
    val state by graph.iphoneKeyMaker.state.collectAsState()
    val openedEpoch = remember { graph.iphoneKeyMaker.state.value.completedEpoch }

    var host by rememberSaveable { mutableStateOf(prefs.getString("host", "").orEmpty().ifBlank { state.host }) }
    var port by rememberSaveable { mutableStateOf(prefs.getInt("port", 22).toString()) }
    var user by rememberSaveable { mutableStateOf(prefs.getString("user", "mobile").orEmpty()) }
    var password by remember { mutableStateOf("") }

    val working = state.running
    val parsedPort = IPhoneKeyMaker.parsePort(port)
    val portError = port.isNotBlank() && parsedPort == null

    LaunchedEffect(state.completedEpoch) {
        if (state.completedEpoch > openedEpoch) {
            password = ""
            onDismiss()
        }
    }

    fun start() {
        val portNumber = parsedPort ?: return
        prefs.edit().putString("host", host.trim()).putInt("port", portNumber).putString("user", user.trim()).apply()
        graph.iphoneKeyMaker.start(host, portNumber, user, password)
    }

    AlertDialog(
        onDismissRequest = {
            if (!working) {
                graph.iphoneKeyMaker.clearError()
                onDismiss()
            }
        },
        properties = DialogProperties(dismissOnClickOutside = false),
        title = { Text(stringResource(R.string.iphone_key_title)) },
        text = {
            Column(
                modifier = Modifier.verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Text(
                    stringResource(R.string.iphone_key_body),
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                OutlinedTextField(
                    value = host,
                    onValueChange = { host = it },
                    label = { Text(stringResource(R.string.iphone_key_host)) },
                    placeholder = { Text("192.168.1.20") },
                    singleLine = true,
                    enabled = !working,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                    modifier = Modifier.fillMaxWidth(),
                )
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedTextField(
                        value = user,
                        onValueChange = { user = it },
                        label = { Text(stringResource(R.string.iphone_key_user)) },
                        singleLine = true,
                        enabled = !working,
                        modifier = Modifier.weight(2f),
                    )
                    OutlinedTextField(
                        value = port,
                        onValueChange = { port = it.filter(Char::isDigit).take(5) },
                        label = { Text(stringResource(R.string.iphone_key_port)) },
                        singleLine = true,
                        isError = portError,
                        enabled = !working,
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                        modifier = Modifier.weight(1f),
                    )
                }
                if (portError) {
                    Text(
                        stringResource(R.string.iphone_key_err_port),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.error,
                    )
                }
                OutlinedTextField(
                    value = password,
                    onValueChange = { password = it },
                    label = { Text(stringResource(R.string.iphone_key_password)) },
                    singleLine = true,
                    enabled = !working,
                    visualTransformation = PasswordVisualTransformation(),
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password),
                    modifier = Modifier.fillMaxWidth(),
                )
                state.step?.let { currentStep ->
                    StepList(
                        current = currentStep,
                        connected = state.connected,
                        appName = state.appName,
                        host = state.host.ifBlank { host.trim() },
                        failed = state.error != null && !working,
                    )
                }
                state.error?.let {
                    Text(
                        stringResource(R.string.iphone_key_failed, it),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.error,
                    )
                }
            }
        },
        confirmButton = {
            TextButton(
                enabled = !working && host.isNotBlank() && user.isNotBlank() && password.isNotEmpty() && parsedPort != null,
                onClick = { start() },
            ) { Text(stringResource(R.string.iphone_key_make)) }
        },
        dismissButton = {
            TextButton(onClick = {
                if (working) {
                    graph.iphoneKeyMaker.cancel()
                } else {
                    graph.iphoneKeyMaker.clearError()
                }
                onDismiss()
            }) { Text(stringResource(R.string.action_cancel)) }
        },
        containerColor = MaterialTheme.colorScheme.surfaceContainer,
    )
}

/** The steps shown to the user, in order; Connected and FoundApp only change labels. */
private val shownSteps = listOf(
    IPhoneKeyMaker.Step.Connect,
    IPhoneKeyMaker.Step.Upload,
    IPhoneKeyMaker.Step.Identify,
    IPhoneKeyMaker.Step.FindApp,
    IPhoneKeyMaker.Step.RestartFairPlay,
    IPhoneKeyMaker.Step.ReadKey,
    IPhoneKeyMaker.Step.Cleanup,
    IPhoneKeyMaker.Step.Import,
)

@Composable
private fun StepList(current: IPhoneKeyMaker.Step, connected: Boolean, appName: String, host: String, failed: Boolean) {
    val currentIndex = shownSteps.indexOf(current)
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        shownSteps.forEachIndexed { index, s ->
            val label = when (s) {
                IPhoneKeyMaker.Step.Connect ->
                    if (connected || index < currentIndex) stringResource(R.string.iphone_key_step_connected)
                    else stringResource(R.string.iphone_key_step_connect, host)
                IPhoneKeyMaker.Step.Upload -> stringResource(R.string.iphone_key_step_upload)
                IPhoneKeyMaker.Step.Identify -> stringResource(R.string.iphone_key_step_identify)
                IPhoneKeyMaker.Step.FindApp ->
                    if (appName.isNotEmpty()) stringResource(R.string.iphone_key_step_found_app, appName)
                    else stringResource(R.string.iphone_key_step_find_app)
                IPhoneKeyMaker.Step.RestartFairPlay -> stringResource(R.string.iphone_key_step_restart)
                IPhoneKeyMaker.Step.ReadKey -> stringResource(R.string.iphone_key_step_read_key)
                IPhoneKeyMaker.Step.Cleanup -> stringResource(R.string.iphone_key_step_cleanup)
                IPhoneKeyMaker.Step.Import -> stringResource(R.string.iphone_key_step_import)
                else -> ""
            }
            val done = index < currentIndex
            val active = index == currentIndex
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                when {
                    done -> Icon(Icons.Rounded.CheckCircle, null, Modifier.size(18.dp), tint = StatusColors.success)
                    active && failed -> Icon(Icons.Rounded.Error, null, Modifier.size(18.dp), tint = StatusColors.danger)
                    active -> CircularProgressIndicator(Modifier.size(16.dp), strokeWidth = 2.dp)
                    else -> Icon(
                        Icons.Rounded.RadioButtonUnchecked, null, Modifier.size(18.dp),
                        tint = MaterialTheme.colorScheme.outlineVariant,
                    )
                }
                Text(
                    label,
                    style = MaterialTheme.typography.bodySmall,
                    color = if (done || active) MaterialTheme.colorScheme.onSurface else MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        }
    }
}
