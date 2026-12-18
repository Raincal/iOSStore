package com.ipadownload.ui.theme

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.ReadOnlyComposable
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/*
 * A fixed mint palette (dynamic color is off so the app keeps one calm look).
 * Text colors are chosen for ≥4.3:1 contrast on their backgrounds.
 */

private val Light = lightColorScheme(
    primary = Color(0xFF0A8A74),
    onPrimary = Color.White,
    primaryContainer = Color(0xFFDDF4EE),
    onPrimaryContainer = Color(0xFF075E50),
    secondary = Color(0xFF4F6B66),
    onSecondary = Color.White,
    secondaryContainer = Color(0xFFE6EFEC),
    onSecondaryContainer = Color(0xFF22332F),
    tertiary = Color(0xFFF2A93B),
    background = Color(0xFFF4F7F6),
    onBackground = Color(0xFF17211F),
    surface = Color(0xFFF4F7F6),
    onSurface = Color(0xFF17211F),
    surfaceVariant = Color(0xFFEAF0EE),
    onSurfaceVariant = Color(0xFF63706C),
    surfaceContainerLowest = Color.White,
    surfaceContainerLow = Color.White,
    surfaceContainer = Color.White,
    surfaceContainerHigh = Color(0xFFF9FBFA),
    surfaceContainerHighest = Color(0xFFEAF0EE),
    outline = Color(0xFFA7B4B0),
    outlineVariant = Color(0xFFE2E9E7),
    error = Color(0xFFC2353A),
)

private val Dark = darkColorScheme(
    primary = Color(0xFF4FD1B5),
    onPrimary = Color(0xFF00382F),
    primaryContainer = Color(0xFF12463D),
    onPrimaryContainer = Color(0xFFB8F0E2),
    secondary = Color(0xFFB0CCC6),
    onSecondary = Color(0xFF1B3531),
    secondaryContainer = Color(0xFF243330),
    onSecondaryContainer = Color(0xFFD2E6E1),
    tertiary = Color(0xFFF5BD63),
    background = Color(0xFF0F1413),
    onBackground = Color(0xFFE3EAE8),
    surface = Color(0xFF0F1413),
    onSurface = Color(0xFFE3EAE8),
    surfaceVariant = Color(0xFF212B29),
    onSurfaceVariant = Color(0xFF9AA8A4),
    surfaceContainerLowest = Color(0xFF141B19),
    surfaceContainerLow = Color(0xFF18201E),
    surfaceContainer = Color(0xFF18201E),
    surfaceContainerHigh = Color(0xFF1D2624),
    surfaceContainerHighest = Color(0xFF212B29),
    outline = Color(0xFF5D6B67),
    outlineVariant = Color(0xFF2A3532),
    error = Color(0xFFFF8A8E),
)

/** Whether the dark palette is active (status colors follow it). */
val LocalDarkTheme = staticCompositionLocalOf { false }

/** Semantic colors for status chips and messages, readable on both palettes. */
object StatusColors {
    val success: Color
        @Composable @ReadOnlyComposable get() = if (LocalDarkTheme.current) Color(0xFF5BD69A) else Color(0xFF13794A)
    val warning: Color
        @Composable @ReadOnlyComposable get() = if (LocalDarkTheme.current) Color(0xFFF2B65A) else Color(0xFF9A5B06)
    val danger: Color
        @Composable @ReadOnlyComposable get() = if (LocalDarkTheme.current) Color(0xFFFF8A8E) else Color(0xFFC2353A)
    val star = Color(0xFFF2A93B)
}

/** Decorative brand colors (never used for body text). */
@Immutable
data class Brand(val mint: Color, val sky: Color, val glow: Color)

val LocalBrand = staticCompositionLocalOf { Brand(Color(0xFF2CC5A4), Color(0xFF7CC8F2), Color(0xFFDDF4EE)) }

private val AppShapes = Shapes(
    extraSmall = RoundedCornerShape(8.dp),
    small = RoundedCornerShape(12.dp),
    medium = RoundedCornerShape(16.dp),
    large = RoundedCornerShape(20.dp),
    extraLarge = RoundedCornerShape(28.dp),
)

private val Base = Typography()

private val AppTypography = Base.copy(
    headlineMedium = Base.headlineMedium.copy(fontSize = 28.sp, lineHeight = 34.sp, fontWeight = FontWeight.Bold),
    headlineSmall = Base.headlineSmall.copy(fontSize = 22.sp, lineHeight = 28.sp, fontWeight = FontWeight.Bold),
    titleLarge = Base.titleLarge.copy(fontSize = 20.sp, lineHeight = 26.sp, fontWeight = FontWeight.SemiBold),
    titleMedium = Base.titleMedium.copy(fontSize = 16.sp, lineHeight = 22.sp, fontWeight = FontWeight.SemiBold),
    titleSmall = Base.titleSmall.copy(fontSize = 14.sp, lineHeight = 20.sp, fontWeight = FontWeight.SemiBold),
    bodyLarge = Base.bodyLarge.copy(fontSize = 16.sp, lineHeight = 23.sp),
    bodyMedium = Base.bodyMedium.copy(fontSize = 14.sp, lineHeight = 21.sp),
    bodySmall = Base.bodySmall.copy(fontSize = 12.sp, lineHeight = 17.sp),
    labelLarge = Base.labelLarge.copy(fontSize = 15.sp, fontWeight = FontWeight.SemiBold),
    labelMedium = Base.labelMedium.copy(fontSize = 12.sp, fontWeight = FontWeight.Medium),
)

/** Small caption above a grouped card ("下载设置"). */
val SectionLabel = TextStyle(fontSize = 13.sp, fontWeight = FontWeight.Medium, letterSpacing = 0.2.sp)

@Composable
fun IpaTheme(content: @Composable () -> Unit) {
    val dark = isSystemInDarkTheme()
    val brand = if (dark) {
        Brand(mint = Color(0xFF3FD3B0), sky = Color(0xFF6BB8E6), glow = Color(0xFF12463D))
    } else {
        Brand(mint = Color(0xFF2CC5A4), sky = Color(0xFF7CC8F2), glow = Color(0xFFDDF4EE))
    }
    CompositionLocalProvider(LocalBrand provides brand, LocalDarkTheme provides dark) {
        MaterialTheme(
            colorScheme = if (dark) Dark else Light,
            shapes = AppShapes,
            typography = AppTypography,
            content = content,
        )
    }
}
