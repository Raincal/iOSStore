package com.ipadownload.ui.me

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.RadioButtonUnchecked
import androidx.compose.material3.Icon
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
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
import com.ipadownload.core.EngineException
import com.ipadownload.core.IPhoneKeyMaker
import com.ipadownload.ui.components.toast
import com.ipadownload.ui.theme.StatusColors
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

/** Asks for the jailbroken iPhone's SSH details and makes the iPhone key from it. */
@Composable
fun IPhoneKeyDialog(graph: AppGraph, onDismiss: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val prefs = remember { context.getSharedPreferences("iphone_key", android.content.Context.MODE_PRIVATE) }
    var host by remember { mutableStateOf(prefs.getString("host", "").orEmpty()) }
    var port by remember { mutableStateOf(prefs.getInt("port", 22).toString()) }
    var user by remember { mutableStateOf(prefs.getString("user", "mobile").orEmpty()) }
    var password by remember { mutableStateOf("") }
    var job by remember { mutableStateOf<Job?>(null) }
    var error by remember { mutableStateOf<String?>(null) }
    var step by remember { mutableStateOf<IPhoneKeyMaker.Step?>(null) }
    var connected by remember { mutableStateOf(false) }
    var appName by remember { mutableStateOf("") }
    val working = job != null

    fun start() {
        val portNumber = port.trim().toIntOrNull()?.takeIf { it in 1..65535 } ?: 22
        prefs.edit().putString("host", host.trim()).putInt("port", portNumber).putString("user", user.trim()).apply()
        error = null
        step = null
        connected = false
        appName = ""
        job = scope.launch {
            try {
                IPhoneKeyMaker.make(context, graph, host, portNumber, user, password) { s, detail ->
                    when (s) {
                        IPhoneKeyMaker.Step.Connected -> {
                            connected = true
                            step = IPhoneKeyMaker.Step.Upload
                        }
                        IPhoneKeyMaker.Step.FoundApp -> appName = detail.removeSuffix(".app")
                        else -> step = s
                    }
                }
                password = ""
                context.toast(context.getString(R.string.iphone_key_ok))
                onDismiss()
            } catch (e: EngineException) {
                error = e.display
            } catch (e: kotlinx.coroutines.CancellationException) {
                throw e
            } catch (e: Exception) {
                error = friendlyError(context, e.message ?: e.toString(), host.trim())
            } finally {
                job = null
            }
        }
    }

    AlertDialog(
        onDismissRequest = { if (!working) onDismiss() },
        properties = DialogProperties(dismissOnClickOutside = false),
        title = { Text(stringResource(R.string.iphone_key_title)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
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
                        enabled = !working,
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                        modifier = Modifier.weight(1f),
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
                if (step != null) {
                    StepList(step!!, connected, appName, host.trim(), failed = error != null && !working)
                }
                error?.let {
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
                enabled = !working && host.isNotBlank() && user.isNotBlank() && password.isNotEmpty(),
                onClick = { start() },
            ) { Text(stringResource(R.string.iphone_key_make)) }
        },
        dismissButton = {
            TextButton(onClick = {
                job?.cancel()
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

private fun friendlyError(context: android.content.Context, raw: String, host: String): String = when {
    "unable to authenticate" in raw -> context.getString(R.string.iphone_key_err_login)
    "i/o timeout" in raw || "connection refused" in raw || "no route to host" in raw ||
        "network is unreachable" in raw -> context.getString(R.string.iphone_key_err_reach, host)
    "incorrect password attempt" in raw || "Sorry, try again" in raw -> context.getString(R.string.iphone_key_err_sudo)
    else -> raw
}
