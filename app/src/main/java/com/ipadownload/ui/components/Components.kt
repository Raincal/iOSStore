package com.ipadownload.ui.components

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.widget.Toast
import androidx.annotation.StringRes
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.SizeTransform
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.animation.togetherWith
import com.ipadownload.R
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ArrowBack
import androidx.compose.material.icons.automirrored.rounded.KeyboardArrowRight
import androidx.compose.material.icons.automirrored.rounded.StarHalf
import androidx.compose.material.icons.rounded.Apps
import androidx.compose.material.icons.rounded.Cancel
import androidx.compose.material.icons.rounded.Check
import androidx.compose.material.icons.rounded.CloudOff
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.KeyboardArrowDown
import androidx.compose.material.icons.rounded.Search
import androidx.compose.material.icons.rounded.Star
import androidx.compose.material.icons.rounded.StarOutline
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.TransformOrigin
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.semantics.Role
import androidx.core.content.ContextCompat
import kotlin.math.roundToInt
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import coil.compose.SubcomposeAsyncImage
import com.ipadownload.core.DownloadEligibility
import com.ipadownload.data.Countries
import com.ipadownload.download.AppDownloadState
import com.ipadownload.ui.theme.LocalBrand
import com.ipadownload.ui.theme.SectionLabel
import com.ipadownload.ui.theme.StatusColors

/* ---------------------------------------------------------------- icons & brand */

@Composable
fun AppIcon(url: String?, size: Dp = 56.dp, modifier: Modifier = Modifier) {
    val shape = RoundedCornerShape(size * 0.225f)
    Box(
        modifier
            .size(size)
            .clip(shape)
            .background(MaterialTheme.colorScheme.surfaceVariant)
            .border(0.75.dp, MaterialTheme.colorScheme.outlineVariant, shape),
        contentAlignment = Alignment.Center,
    ) {
        val placeholder = @Composable {
            Icon(Icons.Rounded.Apps, null, tint = MaterialTheme.colorScheme.outline, modifier = Modifier.size(size * 0.45f))
        }
        if (url != null) {
            SubcomposeAsyncImage(
                model = url,
                contentDescription = null,
                contentScale = ContentScale.Crop,
                modifier = Modifier.fillMaxSize(),
                error = { placeholder() },
            )
        } else {
            placeholder()
        }
    }
}

/** The app mark: renders the iOS Store adaptive launcher icon by default, or a tinted badge for auxiliary icons. */
@Composable
fun BrandLogo(size: Dp = 72.dp, icon: ImageVector? = null) {
    val shape = RoundedCornerShape(size * 0.225f)
    if (icon == null) {
        val context = LocalContext.current
        val bgDrawable = remember(context) { ContextCompat.getDrawable(context, R.drawable.ic_launcher_background)?.mutate() }
        val fgDrawable = remember(context) { ContextCompat.getDrawable(context, R.drawable.ic_launcher_foreground)?.mutate() }
        Canvas(
            Modifier
                .size(size)
                .clip(shape),
        ) {
            // Adaptive icons expose the central 72dp of their 108dp viewport (1.5x scale, -0.25x offset).
            val left = (-this.size.width * 0.25f).roundToInt()
            val top = (-this.size.height * 0.25f).roundToInt()
            val right = (this.size.width * 1.25f).roundToInt()
            val bottom = (this.size.height * 1.25f).roundToInt()
            drawIntoCanvas { canvas ->
                bgDrawable?.let {
                    it.setBounds(left, top, right, bottom)
                    it.draw(canvas.nativeCanvas)
                }
                fgDrawable?.let {
                    it.setBounds(left, top, right, bottom)
                    it.draw(canvas.nativeCanvas)
                }
            }
        }
    } else {
        Box(
            Modifier
                .size(size)
                .clip(shape)
                .background(Brush.linearGradient(listOf(Color(0xFF27DCF2), Color(0xFF0A69F6), Color(0xFF1A3ED6)))),
            contentAlignment = Alignment.Center,
        ) {
            Icon(icon, null, tint = Color.White, modifier = Modifier.size(size * 0.48f))
        }
    }
}

/** A small tinted square holding an icon, used at the start of setting rows. */
@Composable
fun IconBadge(icon: ImageVector, tint: Color = MaterialTheme.colorScheme.primary, size: Dp = 32.dp) {
    Box(
        Modifier
            .size(size)
            .clip(RoundedCornerShape(size * 0.3f))
            .background(tint.copy(alpha = 0.12f)),
        contentAlignment = Alignment.Center,
    ) {
        Icon(icon, null, tint = tint, modifier = Modifier.size(size * 0.58f))
    }
}

/* ---------------------------------------------------------------- headers */

/** Large page title used by the four main tabs. */
@Composable
fun PageHeader(
    title: String,
    subtitle: String? = null,
    actions: @Composable RowScope.() -> Unit = {},
) {
    Row(
        Modifier
            .fillMaxWidth()
            .heightIn(min = 60.dp)
            .padding(start = 20.dp, end = 16.dp, top = 10.dp, bottom = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text(
                title,
                style = MaterialTheme.typography.headlineMedium,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            if (!subtitle.isNullOrBlank()) {
                Text(
                    subtitle,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
        Spacer(Modifier.width(8.dp))
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            content = actions,
        )
    }
}

/** Circular surface icon button placed in a [PageHeader] action slot. */
@Composable
fun HeaderIconButton(
    icon: ImageVector,
    contentDescription: String,
    onClick: () -> Unit,
    enabled: Boolean = true,
) {
    val tint = if (enabled) MaterialTheme.colorScheme.onSurface else MaterialTheme.colorScheme.outline
    Box(
        Modifier
            .size(38.dp)
            .clip(CircleShape)
            .background(MaterialTheme.colorScheme.surfaceContainer)
            .border(1.dp, MaterialTheme.colorScheme.outlineVariant, CircleShape)
            .clickable(enabled = enabled, role = Role.Button, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Icon(icon, contentDescription = contentDescription, tint = tint, modifier = Modifier.size(20.dp))
    }
}

/**
 * Page header with a far-right search button that expands into a full-width search bar
 * occupying the entire top bar when active.
 */
@Composable
fun SearchablePageHeader(
    title: String,
    searching: Boolean,
    query: String,
    onQueryChange: (String) -> Unit,
    placeholder: String,
    onStartSearch: () -> Unit,
    onCloseSearch: () -> Unit,
    subtitle: String? = null,
    onSearch: () -> Unit = {},
    onClearQuery: () -> Unit = { onQueryChange("") },
    autoFocus: Boolean = false,
    onAutoFocusConsumed: () -> Unit = {},
    actions: @Composable RowScope.() -> Unit = {},
) {
    AnimatedContent(
        targetState = searching,
        transitionSpec = {
            if (targetState) {
                (fadeIn(tween(180)) + scaleIn(tween(220), initialScale = 0.94f, transformOrigin = TransformOrigin(1f, 0.5f)))
                    .togetherWith(fadeOut(tween(120)))
            } else {
                fadeIn(tween(180))
                    .togetherWith(fadeOut(tween(140)) + scaleOut(tween(180), targetScale = 0.94f, transformOrigin = TransformOrigin(1f, 0.5f)))
            }.using(SizeTransform(clip = false))
        },
        label = "searchable_page_header",
    ) { expanded ->
        if (expanded) {
            Row(
                Modifier
                    .fillMaxWidth()
                    .heightIn(min = 60.dp)
                    .padding(horizontal = 16.dp, vertical = 7.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                TopBarSearchField(
                    value = query,
                    onValueChange = onQueryChange,
                    placeholder = placeholder,
                    onBack = onCloseSearch,
                    onClear = onClearQuery,
                    onSearch = onSearch,
                    autoFocus = autoFocus,
                    onAutoFocusConsumed = onAutoFocusConsumed,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        } else {
            PageHeader(title = title, subtitle = subtitle) {
                actions()
                HeaderIconButton(
                    icon = Icons.Rounded.Search,
                    contentDescription = stringResource(R.string.action_search),
                    onClick = onStartSearch,
                )
            }
        }
    }
}

@Composable
private fun TopBarSearchField(
    value: String,
    onValueChange: (String) -> Unit,
    placeholder: String,
    onBack: () -> Unit,
    onClear: () -> Unit,
    onSearch: () -> Unit,
    autoFocus: Boolean,
    onAutoFocusConsumed: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val focusRequester = remember { FocusRequester() }
    val keyboard = LocalSoftwareKeyboardController.current
    var focused by remember { mutableStateOf(false) }

    LaunchedEffect(autoFocus) {
        if (autoFocus) {
            runCatching { focusRequester.requestFocus() }
            keyboard?.show()
            onAutoFocusConsumed()
        }
    }

    val borderColor = if (focused) {
        MaterialTheme.colorScheme.primary.copy(alpha = 0.55f)
    } else {
        MaterialTheme.colorScheme.outlineVariant
    }

    Row(
        modifier
            .fillMaxWidth()
            .height(46.dp)
            .clip(CircleShape)
            .background(MaterialTheme.colorScheme.surfaceContainer)
            .border(if (focused) 1.25.dp else 1.dp, borderColor, CircleShape)
            .padding(horizontal = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        IconButton(onClick = onBack, modifier = Modifier.size(38.dp)) {
            Icon(
                Icons.AutoMirrored.Rounded.ArrowBack,
                contentDescription = stringResource(R.string.action_back),
                tint = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.size(20.dp),
            )
        }
        BasicTextField(
            value = value,
            onValueChange = onValueChange,
            singleLine = true,
            textStyle = MaterialTheme.typography.bodyLarge.copy(color = MaterialTheme.colorScheme.onSurface),
            cursorBrush = SolidColor(MaterialTheme.colorScheme.primary),
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
            keyboardActions = KeyboardActions(onSearch = { onSearch() }),
            modifier = Modifier
                .weight(1f)
                .fillMaxHeight()
                .focusRequester(focusRequester)
                .onFocusChanged { focused = it.isFocused },
            decorationBox = { inner ->
                Box(
                    Modifier
                        .fillMaxSize()
                        .padding(start = 2.dp, end = if (value.isNotEmpty()) 2.dp else 12.dp),
                    contentAlignment = Alignment.CenterStart,
                ) {
                    if (value.isEmpty()) {
                        Text(
                            placeholder,
                            style = MaterialTheme.typography.bodyMedium,
                            color = MaterialTheme.colorScheme.outline,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    inner()
                }
            },
        )
        if (value.isNotEmpty()) {
            IconButton(
                onClick = {
                    onClear()
                    runCatching { focusRequester.requestFocus() }
                    keyboard?.show()
                },
                modifier = Modifier.size(38.dp),
            ) {
                Icon(
                    Icons.Rounded.Cancel,
                    contentDescription = stringResource(R.string.search_clear),
                    tint = MaterialTheme.colorScheme.outline,
                    modifier = Modifier.size(18.dp),
                )
            }
        }
    }
}

/** Compact top bar with a back arrow for pushed screens. */
@Composable
fun TopBar(
    title: String,
    onBack: () -> Unit,
    subtitle: String? = null,
    leading: (@Composable () -> Unit)? = null,
    actions: @Composable RowScope.() -> Unit = {},
) {
    Row(
        Modifier
            .fillMaxWidth()
            .heightIn(min = 56.dp)
            .padding(horizontal = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Rounded.ArrowBack, stringResource(R.string.action_back)) }
        if (leading != null) {
            leading()
            Spacer(Modifier.width(10.dp))
        }
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
            if (!subtitle.isNullOrBlank()) {
                Text(
                    subtitle,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
        Row(verticalAlignment = Alignment.CenterVertically, content = actions)
    }
}

/* ---------------------------------------------------------------- buttons */

/** App Store style pill ("下载"): tinted by default, filled for the main action of a card. */
@Composable
fun GetButton(
    text: String? = null,
    onClick: () -> Unit,
    enabled: Boolean = true,
    filled: Boolean = false,
    color: Color = MaterialTheme.colorScheme.primary,
    loading: Boolean = false,
    icon: ImageVector? = null,
) {
    val container = if (filled) color else color.copy(alpha = 0.12f)
    val onPrimary = color == MaterialTheme.colorScheme.primary
    val content = when {
        filled && onPrimary -> MaterialTheme.colorScheme.onPrimary
        filled -> Color.White
        onPrimary -> MaterialTheme.colorScheme.onPrimaryContainer
        else -> color
    }
    val label = text ?: stringResource(R.string.action_download)
    val compact = label.length > 8 || loading || icon != null
    val fg = if (enabled) content else MaterialTheme.colorScheme.outline
    Box(
        Modifier
            .defaultMinSize(minWidth = 64.dp)
            .height(32.dp)
            .clip(CircleShape)
            .background(if (enabled) container else MaterialTheme.colorScheme.surfaceVariant)
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = if (compact) 11.dp else 14.dp),
        contentAlignment = Alignment.Center,
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            if (loading) {
                CircularProgressIndicator(Modifier.size(12.dp), strokeWidth = 1.75.dp, color = fg)
                Spacer(Modifier.width(5.dp))
            } else if (icon != null) {
                Icon(icon, null, tint = fg, modifier = Modifier.size(14.dp))
                Spacer(Modifier.width(4.dp))
            }
            Text(
                label,
                color = fg,
                fontSize = if (compact) 12.sp else 14.sp,
                fontWeight = FontWeight.SemiBold,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
    }
}

/** Full-width main call to action. */
@Composable
fun PrimaryButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    loading: Boolean = false,
    icon: ImageVector? = null,
) {
    val active = enabled && !loading
    Box(
        modifier
            .fillMaxWidth()
            .height(52.dp)
            .clip(CircleShape)
            .background(if (active || loading) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.surfaceVariant)
            .clickable(enabled = active, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            val tint = if (active || loading) MaterialTheme.colorScheme.onPrimary else MaterialTheme.colorScheme.outline
            if (loading) {
                CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp, color = tint)
                Spacer(Modifier.width(10.dp))
            } else if (icon != null) {
                Icon(icon, null, tint = tint, modifier = Modifier.size(20.dp))
                Spacer(Modifier.width(8.dp))
            }
            Text(text, color = tint, style = MaterialTheme.typography.labelLarge)
        }
    }
}

/** Secondary pill: tinted mint (or a given color) background. */
@Composable
fun SoftButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    icon: ImageVector? = null,
    enabled: Boolean = true,
    color: Color = MaterialTheme.colorScheme.primary,
    height: Dp = 44.dp,
) {
    val tint = if (color == MaterialTheme.colorScheme.primary) MaterialTheme.colorScheme.onPrimaryContainer else color
    Box(
        modifier
            .height(height)
            .clip(CircleShape)
            .background(if (enabled) color.copy(alpha = 0.12f) else MaterialTheme.colorScheme.surfaceVariant)
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 16.dp),
        contentAlignment = Alignment.Center,
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            val c = if (enabled) tint else MaterialTheme.colorScheme.outline
            if (icon != null) {
                Icon(icon, null, tint = c, modifier = Modifier.size(18.dp))
                Spacer(Modifier.width(6.dp))
            }
            Text(text, color = c, fontSize = 14.sp, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
    }
}

/* ---------------------------------------------------------------- chips */

/** A compact rounded chip; selected chips are mint. */
@Composable
fun ChoiceChip(
    text: String,
    selected: Boolean = false,
    onClick: () -> Unit,
    leading: String? = null,
    dropdown: Boolean = false,
) {
    val bg = if (selected) MaterialTheme.colorScheme.primaryContainer else MaterialTheme.colorScheme.surfaceContainer
    val fg = if (selected) MaterialTheme.colorScheme.onPrimaryContainer else MaterialTheme.colorScheme.onSurface
    Row(
        Modifier
            .height(34.dp)
            .clip(CircleShape)
            .background(bg)
            .then(
                if (selected) Modifier
                else Modifier.border(1.dp, MaterialTheme.colorScheme.outlineVariant, CircleShape)
            )
            .clickable(onClick = onClick)
            .padding(start = 12.dp, end = if (dropdown) 8.dp else 12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (leading != null) {
            Text(leading, fontSize = 15.sp)
            Spacer(Modifier.width(6.dp))
        }
        Text(text, color = fg, fontSize = 13.sp, fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Medium, maxLines = 1)
        if (dropdown) {
            Icon(Icons.Rounded.KeyboardArrowDown, null, tint = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.size(18.dp))
        }
    }
}

/** Horizontally scrolling text tabs, the selected one in a mint pill. */
@Composable
fun <T> PillTabs(items: List<T>, selected: T, label: @Composable (T) -> String, onSelect: (T) -> Unit, modifier: Modifier = Modifier) {
    Row(
        modifier
            .fillMaxWidth()
            .horizontalScroll(rememberScrollState())
            .padding(horizontal = 16.dp),
        horizontalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        items.forEach { item ->
            val on = item == selected
            Box(
                Modifier
                    .height(36.dp)
                    .clip(CircleShape)
                    .background(if (on) MaterialTheme.colorScheme.primary else Color.Transparent)
                    .clickable { onSelect(item) }
                    .padding(horizontal = 16.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    label(item),
                    color = if (on) MaterialTheme.colorScheme.onPrimary else MaterialTheme.colorScheme.onSurfaceVariant,
                    fontSize = 15.sp,
                    fontWeight = if (on) FontWeight.SemiBold else FontWeight.Medium,
                )
            }
        }
    }
}

/** Two-option segmented switch (iPhone / iPad). */
@Composable
fun <T> Segmented(items: List<T>, selected: T, label: @Composable (T) -> String, onSelect: (T) -> Unit) {
    Row(
        Modifier
            .height(34.dp)
            .clip(CircleShape)
            .background(MaterialTheme.colorScheme.surfaceVariant)
            .padding(3.dp),
    ) {
        items.forEach { item ->
            val on = item == selected
            Box(
                Modifier
                    .fillMaxHeight()
                    .clip(CircleShape)
                    .background(if (on) MaterialTheme.colorScheme.surfaceContainer else Color.Transparent)
                    .clickable { onSelect(item) }
                    .padding(horizontal = 12.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    label(item),
                    fontSize = 13.sp,
                    fontWeight = if (on) FontWeight.SemiBold else FontWeight.Medium,
                    color = if (on) MaterialTheme.colorScheme.onSurface else MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        }
    }
}

@Composable
fun CountryChip(code: String, mismatch: Boolean = false, onClick: () -> Unit) {
    val bg = if (mismatch) StatusColors.warning.copy(alpha = 0.12f) else MaterialTheme.colorScheme.surfaceContainer
    val borderColor = if (mismatch) StatusColors.warning.copy(alpha = 0.35f) else MaterialTheme.colorScheme.outlineVariant
    val fg = if (mismatch) StatusColors.warning else MaterialTheme.colorScheme.onSurface
    val arrowTint = if (mismatch) StatusColors.warning else MaterialTheme.colorScheme.onSurfaceVariant
    Row(
        Modifier
            .height(38.dp)
            .clip(CircleShape)
            .background(bg)
            .border(1.dp, borderColor, CircleShape)
            .clickable(onClick = onClick)
            .padding(start = 12.dp, end = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(flagEmoji(code), fontSize = 15.sp)
        Spacer(Modifier.width(6.dp))
        Text(
            Countries.name(code),
            color = fg,
            fontSize = 13.sp,
            fontWeight = if (mismatch) FontWeight.SemiBold else FontWeight.Medium,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
            modifier = Modifier.widthIn(max = 128.dp),
        )
        Icon(Icons.Rounded.KeyboardArrowDown, null, tint = arrowTint, modifier = Modifier.size(18.dp))
    }
}

@Composable
fun StatusPill(text: String, color: Color, onClick: (() -> Unit)? = null) {
    Surface(
        color = color.copy(alpha = 0.12f),
        shape = CircleShape,
        modifier = if (onClick != null) Modifier.clip(CircleShape).clickable(onClick = onClick) else Modifier,
    ) {
        Text(
            text,
            color = color,
            fontSize = 12.sp,
            fontWeight = FontWeight.Medium,
            modifier = Modifier.padding(horizontal = 9.dp, vertical = 3.dp),
        )
    }
}

/* ---------------------------------------------------------------- fields */

/** Rounded filled search box. */
@Composable
fun SearchField(
    value: String,
    onValueChange: (String) -> Unit,
    placeholder: String,
    modifier: Modifier = Modifier,
    onSearch: () -> Unit = {},
    onFocusChange: (Boolean) -> Unit = {},
) {
    BasicTextField(
        value = value,
        onValueChange = onValueChange,
        singleLine = true,
        textStyle = MaterialTheme.typography.bodyLarge.copy(color = MaterialTheme.colorScheme.onSurface),
        cursorBrush = SolidColor(MaterialTheme.colorScheme.primary),
        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
        keyboardActions = KeyboardActions(onSearch = { onSearch() }),
        modifier = modifier.onFocusChanged { onFocusChange(it.isFocused) },
        decorationBox = { inner ->
            Row(
                Modifier
                    .fillMaxWidth()
                    .height(46.dp)
                    .clip(CircleShape)
                    .background(MaterialTheme.colorScheme.surfaceContainer)
                    .border(1.dp, MaterialTheme.colorScheme.outlineVariant, CircleShape)
                    .padding(start = 14.dp, end = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Icon(Icons.Rounded.Search, null, tint = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.size(20.dp))
                Spacer(Modifier.width(8.dp))
                Box(Modifier.weight(1f)) {
                    if (value.isEmpty()) {
                        Text(
                            placeholder,
                            style = MaterialTheme.typography.bodyMedium,
                            color = MaterialTheme.colorScheme.outline,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    inner()
                }
                if (value.isNotEmpty()) {
                    IconButton(onClick = { onValueChange("") }, modifier = Modifier.size(38.dp)) {
                        Icon(Icons.Rounded.Cancel, stringResource(R.string.search_clear), tint = MaterialTheme.colorScheme.outline, modifier = Modifier.size(18.dp))
                    }
                } else {
                    Spacer(Modifier.width(10.dp))
                }
            }
        },
    )
}

/* ---------------------------------------------------------------- lists */

/** An app row: icon, name, bundle ID, version line, optional status notice, and an optional action pill. */
@Composable
fun AppRow(
    icon: String?,
    name: String,
    bundleId: String,
    version: String?,
    meta: String?,
    leading: String? = null,
    onClick: () -> Unit,
    onDownload: (() -> Unit)? = null,
    actionLabel: String? = null,
    actionColor: Color = MaterialTheme.colorScheme.primary,
    notice: String? = null,
    noticeColor: Color = StatusColors.warning,
    downloadState: AppDownloadState = AppDownloadState.Idle,
) {
    Row(
        Modifier
            .fillMaxWidth()
            .clickable(onClick = onClick)
            .padding(horizontal = 20.dp, vertical = 9.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (leading != null) {
            val rank = leading.toIntOrNull()
            Text(
                leading,
                modifier = Modifier.width(30.dp),
                fontSize = if (leading.length > 2) 13.sp else 16.sp,
                fontWeight = FontWeight.Bold,
                color = if (rank != null && rank <= 3) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.outline,
            )
        }
        AppIcon(icon, 58.dp)
        Spacer(Modifier.width(14.dp))
        Column(Modifier.weight(1f)) {
            Text(name, style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
            if (bundleId.isNotEmpty()) {
                Text(
                    bundleId,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            val line = listOfNotNull(version?.takeIf { it.isNotBlank() }?.let { "v$it" }, meta?.takeIf { it.isNotBlank() })
                .joinToString(" · ")
            if (line.isNotEmpty()) {
                Text(
                    line,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.outline,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            if (!notice.isNullOrBlank() && downloadState is AppDownloadState.Idle) {
                Spacer(Modifier.height(2.dp))
                Text(
                    notice,
                    fontSize = 11.5.sp,
                    lineHeight = 15.sp,
                    fontWeight = FontWeight.Medium,
                    color = noticeColor,
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
        if (onDownload != null) {
            Spacer(Modifier.width(10.dp))
            when (downloadState) {
                AppDownloadState.Idle -> GetButton(actionLabel, onClick = onDownload, color = actionColor)
                is AppDownloadState.Queued -> GetButton(
                    text = stringResource(R.string.btn_queued),
                    onClick = onDownload,
                    loading = true,
                    color = MaterialTheme.colorScheme.primary,
                )
                is AppDownloadState.Downloading -> {
                    val label = when {
                        downloadState.decrypting -> stringResource(R.string.btn_decrypting)
                        downloadState.percent != null -> "${downloadState.percent}%"
                        else -> stringResource(R.string.btn_downloading)
                    }
                    GetButton(
                        text = label,
                        onClick = onDownload,
                        loading = true,
                        color = MaterialTheme.colorScheme.primary,
                    )
                }
                is AppDownloadState.Downloaded -> GetButton(
                    text = stringResource(R.string.btn_downloaded),
                    onClick = onDownload,
                    icon = Icons.Rounded.Check,
                    color = StatusColors.success,
                )
            }
        }
    }
}

@Composable
fun RatingStars(rating: Double, size: Dp = 14.dp, tint: Color = StatusColors.star) {
    Row {
        for (index in 1..5) {
            val icon = when {
                rating >= index -> Icons.Rounded.Star
                rating >= index - 0.5 -> Icons.AutoMirrored.Rounded.StarHalf
                else -> Icons.Rounded.StarOutline
            }
            Icon(icon, null, tint = tint, modifier = Modifier.size(size))
        }
    }
}

/* ---------------------------------------------------------------- cards & settings */

/** White rounded card. A title, when given, sits inside at the top. */
@Composable
fun SectionCard(title: String? = null, modifier: Modifier = Modifier, content: @Composable () -> Unit) {
    Surface(
        modifier = modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp, vertical = 6.dp),
        shape = MaterialTheme.shapes.large,
        color = MaterialTheme.colorScheme.surfaceContainer,
    ) {
        Column(Modifier.padding(16.dp)) {
            if (title != null) {
                Text(title, style = MaterialTheme.typography.titleSmall)
                Spacer(Modifier.height(8.dp))
            }
            content()
        }
    }
}

/** Grouped settings card with a caption above it. */
@Composable
fun SettingsGroup(label: String? = null, content: @Composable ColumnScope.() -> Unit) {
    Column(Modifier.padding(horizontal = 16.dp, vertical = 6.dp)) {
        if (label != null) {
            Text(
                label,
                style = SectionLabel,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(start = 6.dp, bottom = 6.dp),
            )
        }
        Surface(shape = MaterialTheme.shapes.large, color = MaterialTheme.colorScheme.surfaceContainer) {
            Column(Modifier.padding(vertical = 4.dp), content = content)
        }
    }
}

@Composable
fun SettingRow(
    title: String,
    subtitle: String? = null,
    icon: ImageVector? = null,
    iconTint: Color = MaterialTheme.colorScheme.primary,
    value: String? = null,
    danger: Boolean = false,
    chevron: Boolean = true,
    onClick: (() -> Unit)? = null,
    rowModifier: Modifier = Modifier,
    trailing: (@Composable () -> Unit)? = null,
) {
    Row(
        Modifier
            .fillMaxWidth()
            .then(if (onClick != null) Modifier.clickable(onClick = onClick) else Modifier)
            .then(rowModifier)
            .heightIn(min = 52.dp)
            .padding(horizontal = 14.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (icon != null) {
            IconBadge(icon, if (danger) StatusColors.danger else iconTint)
            Spacer(Modifier.width(12.dp))
        }
        Column(Modifier.weight(1f)) {
            Text(
                title,
                style = MaterialTheme.typography.bodyLarge,
                color = if (danger) StatusColors.danger else MaterialTheme.colorScheme.onSurface,
            )
            if (!subtitle.isNullOrBlank()) {
                Text(subtitle, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        if (value != null) {
            Spacer(Modifier.width(12.dp))
            Text(
                value,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                textAlign = TextAlign.End,
                modifier = Modifier.widthIn(max = 190.dp),
            )
        }
        if (trailing != null) {
            Spacer(Modifier.width(8.dp))
            trailing()
        } else if (onClick != null && chevron) {
            Icon(Icons.AutoMirrored.Rounded.KeyboardArrowRight, null, tint = MaterialTheme.colorScheme.outline)
        }
    }
}

@Composable
fun SettingSwitch(
    title: String,
    subtitle: String? = null,
    icon: ImageVector? = null,
    checked: Boolean,
    onChange: (Boolean) -> Unit,
) {
    SettingRow(
        title = title,
        subtitle = subtitle,
        icon = icon,
        rowModifier = Modifier.toggleable(value = checked, role = Role.Switch, onValueChange = onChange),
        trailing = {
            Switch(
                checked = checked,
                onCheckedChange = null,
                colors = SwitchDefaults.colors(
                    checkedTrackColor = MaterialTheme.colorScheme.primary,
                    uncheckedBorderColor = MaterialTheme.colorScheme.outlineVariant,
                    uncheckedTrackColor = MaterialTheme.colorScheme.surfaceVariant,
                ),
            )
        },
    )
}

/** Label/value line inside a card. */
@Composable
fun InfoRow(label: String, value: String, onClick: (() -> Unit)? = null) {
    Row(
        Modifier
            .fillMaxWidth()
            .then(if (onClick != null) Modifier.clickable(onClick = onClick) else Modifier)
            .padding(vertical = 9.dp),
        verticalAlignment = Alignment.Top,
    ) {
        Text(
            label,
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.width(92.dp),
        )
        Text(
            value,
            style = MaterialTheme.typography.bodyMedium,
            modifier = Modifier.weight(1f),
            textAlign = TextAlign.End,
            color = if (onClick != null) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurface,
        )
    }
}

/* ---------------------------------------------------------------- states */

@Composable
fun CenteredLoading(text: String? = null) {
    Column(
        Modifier
            .fillMaxSize()
            .padding(32.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        CircularProgressIndicator(Modifier.size(32.dp), strokeWidth = 3.dp, color = MaterialTheme.colorScheme.primary)
        if (text != null) {
            Spacer(Modifier.height(14.dp))
            Text(text, color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodyMedium)
        }
    }
}

@Composable
fun EmptyState(
    text: String,
    icon: ImageVector = Icons.Rounded.Search,
    title: String? = null,
    action: (@Composable () -> Unit)? = null,
) {
    val brand = LocalBrand.current
    Column(
        Modifier
            .fillMaxSize()
            .padding(horizontal = 40.dp, vertical = 32.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        Box(
            Modifier
                .size(88.dp)
                .clip(CircleShape)
                .background(brand.glow),
            contentAlignment = Alignment.Center,
        ) {
            Icon(icon, null, modifier = Modifier.size(40.dp), tint = MaterialTheme.colorScheme.primary)
        }
        Spacer(Modifier.height(18.dp))
        if (title != null) {
            Text(title, style = MaterialTheme.typography.titleMedium, textAlign = TextAlign.Center)
            Spacer(Modifier.height(6.dp))
        }
        Text(
            text,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            style = MaterialTheme.typography.bodyMedium,
            textAlign = TextAlign.Center,
        )
        if (action != null) {
            Spacer(Modifier.height(22.dp))
            action()
        }
    }
}

@Composable
fun ErrorState(message: String, onRetry: (() -> Unit)?) {
    EmptyState(message, Icons.Rounded.CloudOff, title = stringResource(R.string.common_problem)) {
        if (onRetry != null) SoftButton(stringResource(R.string.action_retry), onClick = onRetry, modifier = Modifier.width(140.dp))
    }
}

/* ---------------------------------------------------------------- pickers */

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun CountryPickerDialog(
    current: String,
    accountCountry: String? = null,
    onDismiss: () -> Unit,
    onPick: (String) -> Unit,
) {
    var query by remember { mutableStateOf("") }
    var pendingSwitch by remember { mutableStateOf<String?>(null) }
    val normalizedAccount = accountCountry?.uppercase()?.takeIf { it.isNotBlank() }
    val countries = remember(query) {
        Countries.all.filter {
            query.isBlank() || it.name.contains(query, ignoreCase = true) || it.code.contains(query, ignoreCase = true)
        }
    }
    val handlePick: (String) -> Unit = { picked ->
        if (normalizedAccount != null &&
            DownloadEligibility.isRegionMismatch(normalizedAccount, picked) &&
            !picked.equals(current, ignoreCase = true)
        ) {
            pendingSwitch = picked
        } else {
            onPick(picked)
        }
    }
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        containerColor = MaterialTheme.colorScheme.surfaceContainer,
    ) {
        Column(Modifier.fillMaxHeight(0.82f)) {
            Text(
                stringResource(R.string.region_title),
                style = MaterialTheme.typography.titleLarge,
                modifier = Modifier.padding(horizontal = 20.dp),
            )
            if (normalizedAccount != null) {
                Spacer(Modifier.height(10.dp))
                Surface(
                    shape = RoundedCornerShape(12.dp),
                    color = StatusColors.warning.copy(alpha = 0.09f),
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 16.dp),
                ) {
                    Row(
                        Modifier.padding(horizontal = 12.dp, vertical = 9.dp),
                        verticalAlignment = Alignment.Top,
                    ) {
                        Icon(
                            Icons.Rounded.Info,
                            contentDescription = null,
                            tint = StatusColors.warning,
                            modifier = Modifier
                                .padding(top = 1.dp)
                                .size(16.dp),
                        )
                        Spacer(Modifier.width(8.dp))
                        Text(
                            stringResource(
                                R.string.region_picker_notice,
                                "${flagEmoji(normalizedAccount)} ${Countries.name(normalizedAccount)}",
                            ),
                            style = MaterialTheme.typography.bodySmall,
                            color = StatusColors.warning,
                        )
                    }
                }
            }
            Spacer(Modifier.height(12.dp))
            SearchField(
                value = query,
                onValueChange = { query = it },
                placeholder = stringResource(R.string.region_search),
                modifier = Modifier.padding(horizontal = 16.dp),
            )
            Spacer(Modifier.height(8.dp))
            LazyColumn(Modifier.weight(1f), contentPadding = PaddingValues(bottom = 16.dp)) {
                countries.forEachIndexed { index, country ->
                    if (query.isBlank() && (index == 0 || index == PINNED_COUNTRIES)) {
                        item(key = "header-$index") {
                            Text(
                                if (index == 0) stringResource(R.string.region_common) else stringResource(R.string.region_all),
                                style = SectionLabel,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                modifier = Modifier.padding(start = 20.dp, top = 12.dp, bottom = 2.dp),
                            )
                        }
                    }
                    item(key = country.code) {
                        CountryItem(
                            country = country,
                            on = country.code.equals(current, ignoreCase = true),
                            isAccountRegion = normalizedAccount != null && country.code.equals(normalizedAccount, ignoreCase = true),
                            onPick = handlePick,
                        )
                    }
                }
            }
        }
    }

    val target = pendingSwitch
    if (target != null && normalizedAccount != null) {
        AlertDialog(
            onDismissRequest = { pendingSwitch = null },
            title = { Text(stringResource(R.string.region_switch_warn_title)) },
            text = {
                Text(
                    stringResource(
                        R.string.region_switch_warn_body,
                        "${flagEmoji(normalizedAccount)} ${Countries.name(normalizedAccount)}",
                        "${flagEmoji(target)} ${Countries.name(target)}",
                    ),
                )
            },
            confirmButton = {
                TextButton(
                    onClick = {
                        pendingSwitch = null
                        onPick(target)
                    },
                ) {
                    Text(stringResource(R.string.region_switch_confirm), color = StatusColors.warning)
                }
            },
            dismissButton = {
                TextButton(onClick = { pendingSwitch = null }) {
                    Text(stringResource(R.string.action_cancel))
                }
            },
            containerColor = MaterialTheme.colorScheme.surfaceContainer,
        )
    }
}

/** Countries.all lists this many frequently used storefronts first. */
private const val PINNED_COUNTRIES = 8

@Composable
private fun CountryItem(
    country: Countries.Country,
    on: Boolean,
    isAccountRegion: Boolean = false,
    onPick: (String) -> Unit,
) {
    Row(
        Modifier
            .fillMaxWidth()
            .clickable { onPick(country.code) }
            .padding(horizontal = 20.dp, vertical = 13.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(flagEmoji(country.code), fontSize = 20.sp)
        Spacer(Modifier.width(14.dp))
        Text(
            country.name,
            style = MaterialTheme.typography.bodyLarge,
            fontWeight = if (on) FontWeight.SemiBold else FontWeight.Normal,
            color = if (on) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurface,
            modifier = Modifier.weight(1f),
        )
        if (isAccountRegion) {
            StatusPill(stringResource(R.string.region_account_badge), MaterialTheme.colorScheme.primary)
            Spacer(Modifier.width(8.dp))
        }
        Text(country.code, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.outline)
        if (on) {
            Spacer(Modifier.width(8.dp))
            Icon(Icons.Rounded.Check, null, tint = MaterialTheme.colorScheme.primary, modifier = Modifier.size(18.dp))
        }
    }
}

@Composable
fun ParallelDownloadsDialog(
    current: Int,
    onDismiss: () -> Unit,
    onPick: (Int) -> Unit,
) {
    androidx.compose.material3.AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.me_parallel_downloads_dialog_title)) },
        text = {
            Column {
                Text(
                    stringResource(R.string.me_parallel_downloads_dialog_desc),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(10.dp))
                for (count in com.ipadownload.data.Settings.MIN_CONCURRENT_DOWNLOADS..com.ipadownload.data.Settings.MAX_CONCURRENT_DOWNLOADS) {
                    val selected = count == current
                    val label = when (count) {
                        1 -> stringResource(R.string.me_parallel_option_single)
                        com.ipadownload.data.Settings.DEFAULT_CONCURRENT_DOWNLOADS ->
                            stringResource(R.string.me_parallel_option_recommended, count)
                        else -> stringResource(R.string.me_parallel_downloads_value, count)
                    }
                    Row(
                        Modifier
                            .fillMaxWidth()
                            .clip(MaterialTheme.shapes.medium)
                            .clickable { onPick(count) }
                            .padding(horizontal = 10.dp, vertical = 11.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Text(
                            label,
                            style = MaterialTheme.typography.bodyLarge,
                            fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                            color = if (selected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurface,
                            modifier = Modifier.weight(1f),
                        )
                        if (selected) {
                            Icon(
                                Icons.Rounded.Check,
                                contentDescription = null,
                                tint = MaterialTheme.colorScheme.primary,
                                modifier = Modifier.size(18.dp),
                            )
                        }
                    }
                }
            }
        },
        confirmButton = {
            androidx.compose.material3.TextButton(onClick = onDismiss) {
                Text(stringResource(R.string.action_cancel))
            }
        },
        containerColor = MaterialTheme.colorScheme.surfaceContainer,
    )
}

/* ---------------------------------------------------------------- helpers */

val ListPadding = PaddingValues(bottom = 24.dp)

/** "US" → 🇺🇸 */
fun flagEmoji(code: String): String {
    val upper = code.uppercase()
    if (upper.length != 2 || !upper.all { it in 'A'..'Z' }) return "🌐"
    return buildString { upper.forEach { appendCodePoint(0x1F1E6 + (it - 'A')) } }
}

fun Context.copyText(label: String, text: String) {
    val clipboard = getSystemService(ClipboardManager::class.java)
    clipboard.setPrimaryClip(ClipData.newPlainText(label, text))
    Toast.makeText(this, getString(R.string.common_copied, label), Toast.LENGTH_SHORT).show()
}

fun Context.toast(text: String) = Toast.makeText(this, text, Toast.LENGTH_SHORT).show()

fun formatCount(count: Long?): String {
    val n = count ?: 0
    return if (java.util.Locale.getDefault().language == "zh") when {
        n >= 100_000_000 -> "%.1f亿".format(n / 100_000_000.0)
        n >= 10_000 -> "%.1f万".format(n / 10_000.0)
        else -> n.toString()
    } else when {
        n >= 1_000_000_000 -> "%.1fB".format(n / 1_000_000_000.0)
        n >= 1_000_000 -> "%.1fM".format(n / 1_000_000.0)
        n >= 1_000 -> "%.1fK".format(n / 1_000.0)
        else -> n.toString()
    }
}

/** "2025-12-12T08:00:00Z" → "2025-12-12". */
fun shortDate(value: String?): String = value?.take(10).orEmpty()

/** Localized label for a native engine operation stage, falling back to the raw stage name. */
@Composable
fun stageLabel(stage: String): String {
    val res = com.ipadownload.download.stageLabelRes(stage)
    return if (res == 0) stage else stringResource(res)
}
