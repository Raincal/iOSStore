package com.ipadownload.ui.login

import com.ipadownload.R
import androidx.compose.ui.res.stringResource
import android.app.Application
import android.content.Intent
import android.net.Uri
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.OpenInNew
import androidx.compose.material.icons.rounded.Devices
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material.icons.rounded.PhonelinkLock
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Shield
import androidx.compose.material.icons.rounded.Sms
import androidx.compose.material.icons.rounded.Visibility
import androidx.compose.material.icons.rounded.VisibilityOff
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import androidx.lifecycle.viewmodel.compose.viewModel
import com.ipadownload.IpaApp
import com.ipadownload.core.EngineEvent
import com.ipadownload.core.EngineException
import com.ipadownload.ui.components.stageLabel
import com.ipadownload.ui.components.BrandLogo
import com.ipadownload.ui.components.PrimaryButton
import com.ipadownload.ui.theme.StatusColors
import kotlinx.coroutines.launch

class LoginViewModel(application: Application) : AndroidViewModel(application) {
    private val session = (application as IpaApp).graph.session

    var busy by mutableStateOf(false); private set
    var stage by mutableStateOf(""); private set
    var error by mutableStateOf<String?>(null); private set
    var needsCode by mutableStateOf(false); private set
    var done by mutableStateOf(false); private set
    var notice by mutableStateOf<String?>(null); private set

    fun resetToCredentials() {
        if (busy) return
        needsCode = false
        error = null
        notice = null
    }

    fun login(email: String, password: String, code: String) {
        if (busy) return
        if (needsCode && code.filter(Char::isDigit).length != 6) {
            error = getApplication<Application>().getString(R.string.login_need_code)
            return
        }
        signIn(email, password, if (needsCode) code.filter(Char::isDigit) else "")
    }

    // Apple pushes a new code to the account's trusted devices whenever the
    // password is sent without one, so asking again is just a code-less sign-in.
    fun requestNewCode(email: String, password: String) = signIn(email, password, "", resend = true)

    private fun signIn(email: String, password: String, code: String, resend: Boolean = false) {
        if (busy) return
        if (email.isBlank() || password.isEmpty()) {
            error = getApplication<Application>().getString(R.string.login_need_credentials)
            return
        }
        busy = true
        error = null
        notice = null
        stage = "Preparing"
        viewModelScope.launch {
            try {
                session.login(email, password, code) { event ->
                    if (event is EngineEvent.Progress) stage = event.stage
                }
                done = true
            } catch (e: EngineException) {
                if (e.needsVerificationCode) {
                    needsCode = true
                    when {
                        resend -> notice = getApplication<Application>().getString(R.string.login_code_resent)
                        code.isNotEmpty() -> error = getApplication<Application>().getString(R.string.login_code_invalid)
                    }
                } else {
                    error = formatLoginError(e)
                }
            } catch (e: Exception) {
                error = e.message ?: e.toString()
            } finally {
                busy = false
                stage = ""
            }
        }
    }

    private fun formatLoginError(e: EngineException): String = when (e.kind) {
        "AuthenticationRejected" -> {
            val reason = e.detail
                .substringAfter("Apple authentication failed:", "")
                .trim()
                .takeIf { it.isNotEmpty() && !it.contains("http://") && !it.contains("https://") }
            if (reason != null) {
                getApplication<Application>().getString(R.string.login_rejected_reason, reason)
            } else {
                getApplication<Application>().getString(R.string.login_rejected)
            }
        }
        "NetworkUnavailable" -> getApplication<Application>().getString(R.string.login_network)
        else -> {
            val base = e.display
            val conciseDetail = e.detail
                .lineSequence()
                .firstOrNull()
                ?.trim()
                ?.take(160)
                ?.takeIf { it.isNotEmpty() && !base.contains(it) }
            if (conciseDetail != null) "$base\n$conciseDetail" else base
        }
    }
}

@Composable
fun LoginScreen(vmKey: String, onSignedIn: () -> Unit, onSkip: (() -> Unit)?) {
    val vm: LoginViewModel = viewModel(key = vmKey)
    val context = LocalContext.current
    val currentEmail = (context.applicationContext as IpaApp).graph.session.account.value?.email.orEmpty()
    var email by rememberSaveable(vmKey) { mutableStateOf(currentEmail) }
    var password by rememberSaveable(vmKey) { mutableStateOf("") }
    var code by rememberSaveable(vmKey) { mutableStateOf("") }
    var showPassword by rememberSaveable(vmKey) { mutableStateOf(false) }
    var showCodeHelp by rememberSaveable(vmKey) { mutableStateOf(false) }
    LaunchedEffect(vm.done) { if (vm.done) onSignedIn() }
    val submit = { vm.login(email, password, code) }

    Column(
        Modifier
            .fillMaxSize()
            .statusBarsPadding()
            .navigationBarsPadding()
            .imePadding(),
    ) {
        Column(
            Modifier
                .weight(1f)
                .verticalScroll(rememberScrollState())
                .padding(horizontal = 24.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Spacer(Modifier.height(48.dp))
            BrandLogo(72.dp, icon = if (vm.needsCode) Icons.Rounded.PhonelinkLock else Icons.Rounded.Lock)
            Spacer(Modifier.height(22.dp))
            Text(
                if (vm.needsCode) stringResource(R.string.login_title_code) else stringResource(R.string.login_title),
                style = MaterialTheme.typography.headlineSmall,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(8.dp))
            Text(
                if (vm.needsCode) {
                    stringResource(R.string.login_subtitle_code, email)
                } else {
                    stringResource(R.string.login_subtitle)
                },
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(32.dp))

            if (!vm.needsCode) {
                FilledField(
                    value = email,
                    onValueChange = { email = it },
                    placeholder = stringResource(R.string.login_apple_id),
                    enabled = !vm.busy,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Email, imeAction = ImeAction.Next),
                )
                Spacer(Modifier.height(12.dp))
                FilledField(
                    value = password,
                    onValueChange = { password = it },
                    placeholder = stringResource(R.string.login_password),
                    enabled = !vm.busy,
                    visualTransformation = if (showPassword) VisualTransformation.None else PasswordVisualTransformation(),
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password, imeAction = ImeAction.Done),
                    keyboardActions = KeyboardActions(onDone = { submit() }),
                    trailing = {
                        IconButton(onClick = { showPassword = !showPassword }) {
                            Icon(
                                if (showPassword) Icons.Rounded.VisibilityOff else Icons.Rounded.Visibility,
                                if (showPassword) stringResource(R.string.login_hide_password) else stringResource(R.string.login_show_password),
                                tint = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                    },
                )
            }

            AnimatedVisibility(vm.needsCode) {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    FilledField(
                        value = code,
                        onValueChange = { value -> code = value.filter(Char::isDigit).take(6) },
                        placeholder = stringResource(R.string.login_code),
                        enabled = !vm.busy,
                        textStyle = TextStyle(fontSize = 24.sp, letterSpacing = 8.sp, fontWeight = FontWeight.SemiBold, textAlign = TextAlign.Center),
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.NumberPassword, imeAction = ImeAction.Done),
                        keyboardActions = KeyboardActions(onDone = { submit() }),
                        height = 60,
                    )
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        TextButton(onClick = { showCodeHelp = !showCodeHelp }) {
                            Text(stringResource(R.string.login_code_help_toggle), color = MaterialTheme.colorScheme.primary)
                        }
                        TextButton(
                            onClick = {
                                code = ""
                                showCodeHelp = false
                                vm.resetToCredentials()
                            },
                            enabled = !vm.busy,
                        ) {
                            Text(stringResource(R.string.login_back_edit), color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                    }
                    AnimatedVisibility(showCodeHelp) {
                        CodeHelp(
                            busy = vm.busy,
                            onRequestNewCode = {
                                code = ""
                                vm.requestNewCode(email, password)
                            },
                        )
                    }
                }
            }

            vm.notice?.let {
                Spacer(Modifier.height(14.dp))
                Surface(shape = MaterialTheme.shapes.medium, color = StatusColors.success.copy(alpha = 0.08f)) {
                    Text(
                        it,
                        color = StatusColors.success,
                        style = MaterialTheme.typography.bodySmall,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 14.dp, vertical = 10.dp),
                    )
                }
            }

            vm.error?.let {
                Spacer(Modifier.height(14.dp))
                Surface(shape = MaterialTheme.shapes.medium, color = StatusColors.danger.copy(alpha = 0.08f)) {
                    Text(
                        it,
                        color = StatusColors.danger,
                        style = MaterialTheme.typography.bodySmall,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 14.dp, vertical = 10.dp),
                    )
                }
            }

            Spacer(Modifier.height(24.dp))
            PrimaryButton(
                text = when {
                    vm.busy -> stageLabel(vm.stage).ifBlank { stringResource(R.string.login_signing_in) }
                    vm.needsCode -> stringResource(R.string.login_button_verify)
                    else -> stringResource(R.string.login_button)
                },
                onClick = submit,
                loading = vm.busy,
            )
            Spacer(Modifier.height(20.dp))
            Icon(Icons.Rounded.Shield, null, tint = MaterialTheme.colorScheme.outline, modifier = Modifier.size(16.dp))
            Spacer(Modifier.height(4.dp))
            Text(
                stringResource(R.string.login_privacy),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.outline,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(24.dp))
        }
        if (onSkip != null) {
            Box(
                Modifier
                    .fillMaxWidth()
                    .padding(bottom = 12.dp),
                contentAlignment = Alignment.Center,
            ) {
                TextButton(onClick = onSkip, enabled = !vm.busy) {
                    Text(stringResource(R.string.login_skip), color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
        }
    }
}

private const val APPLE_ACCOUNT_URL = "https://account.apple.com"

// The App Store sign-in protocol cannot choose where Apple delivers the code:
// it is always pushed to the account's trusted Apple devices. These are the
// other ways Apple offers to get a valid code, plus a way to ask again.
@Composable
private fun CodeHelp(busy: Boolean, onRequestNewCode: () -> Unit) {
    val context = LocalContext.current
    Surface(
        shape = MaterialTheme.shapes.medium,
        color = MaterialTheme.colorScheme.surfaceContainer,
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 4.dp),
    ) {
        Column(Modifier.padding(horizontal = 16.dp, vertical = 14.dp)) {
            CodeHelpItem(
                Icons.Rounded.Devices,
                stringResource(R.string.login_code_help_device_title),
                stringResource(R.string.login_code_help_device_body),
            )
            Spacer(Modifier.height(14.dp))
            CodeHelpItem(
                Icons.Rounded.Sms,
                stringResource(R.string.login_code_help_phone_title),
                stringResource(R.string.login_code_help_phone_body),
            ) {
                TextButton(
                    onClick = {
                        runCatching { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(APPLE_ACCOUNT_URL))) }
                    },
                    contentPadding = PaddingValues(horizontal = 0.dp),
                ) {
                    Icon(Icons.AutoMirrored.Rounded.OpenInNew, null, modifier = Modifier.size(16.dp))
                    Spacer(Modifier.width(6.dp))
                    Text(stringResource(R.string.login_code_help_open_account))
                }
            }
            Spacer(Modifier.height(14.dp))
            CodeHelpItem(
                Icons.Rounded.Refresh,
                stringResource(R.string.login_code_help_none_title),
                stringResource(R.string.login_code_help_none_body),
            ) {
                TextButton(
                    onClick = onRequestNewCode,
                    enabled = !busy,
                    contentPadding = PaddingValues(horizontal = 0.dp),
                ) {
                    Text(stringResource(R.string.login_code_resend))
                }
            }
        }
    }
}

@Composable
private fun CodeHelpItem(
    icon: ImageVector,
    title: String,
    body: String,
    action: (@Composable () -> Unit)? = null,
) {
    Row {
        Icon(
            icon,
            null,
            tint = MaterialTheme.colorScheme.primary,
            modifier = Modifier
                .padding(top = 1.dp)
                .size(18.dp),
        )
        Spacer(Modifier.width(10.dp))
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.titleSmall)
            Spacer(Modifier.height(2.dp))
            Text(body, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            action?.invoke()
        }
    }
}

@Composable
private fun FilledField(
    value: String,
    onValueChange: (String) -> Unit,
    placeholder: String,
    enabled: Boolean,
    keyboardOptions: KeyboardOptions,
    keyboardActions: KeyboardActions = KeyboardActions.Default,
    visualTransformation: VisualTransformation = VisualTransformation.None,
    textStyle: TextStyle = MaterialTheme.typography.bodyLarge,
    height: Int = 54,
    trailing: (@Composable () -> Unit)? = null,
) {
    val centered = textStyle.textAlign == TextAlign.Center
    BasicTextField(
        value = value,
        onValueChange = onValueChange,
        enabled = enabled,
        singleLine = true,
        textStyle = textStyle.copy(color = MaterialTheme.colorScheme.onSurface),
        cursorBrush = SolidColor(MaterialTheme.colorScheme.primary),
        keyboardOptions = keyboardOptions,
        keyboardActions = keyboardActions,
        visualTransformation = visualTransformation,
        decorationBox = { inner ->
            Row(
                Modifier
                    .fillMaxWidth()
                    .height(height.dp)
                    .clip(MaterialTheme.shapes.medium)
                    .background(MaterialTheme.colorScheme.surfaceContainer)
                    .border(1.dp, MaterialTheme.colorScheme.outlineVariant, MaterialTheme.shapes.medium)
                    .padding(start = 16.dp, end = if (trailing != null) 4.dp else 16.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Box(Modifier.weight(1f), contentAlignment = if (centered) Alignment.Center else Alignment.CenterStart) {
                    if (value.isEmpty()) {
                        Text(
                            placeholder,
                            style = if (centered) MaterialTheme.typography.bodyLarge else textStyle,
                            color = MaterialTheme.colorScheme.outline,
                        )
                    }
                    inner()
                }
                trailing?.invoke()
            }
        },
    )
}
