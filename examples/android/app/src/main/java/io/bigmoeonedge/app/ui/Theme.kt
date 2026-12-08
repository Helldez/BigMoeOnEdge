package io.bigmoeonedge.app.ui

import android.app.Activity
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.ButtonColors
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.ColorScheme
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButtonColors
import androidx.compose.material3.IconButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBarColors
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.em
import androidx.compose.ui.unit.sp
import androidx.core.view.WindowCompat
import io.bigmoeonedge.app.R

/*
 * The instrument look (docs/design.md): sheets framed by a hairline with soft corners, round-ended
 * controls, ink as the accent and colour only where a role carries it. Every colour comes from the
 * palette the person chose (Palettes.kt, generated from design/palettes.json); every face from
 * Fonts.kt. No colour value is written here.
 */

/** The palette drawn now; the first one until a [BmoeTheme] provides the chosen one. */
val LocalPalette = staticCompositionLocalOf { Palettes.first() }

/** The palette with [id], or the default one for an id this build does not carry. */
fun paletteById(id: String): Palette = Palettes.firstOrNull { it.id == id } ?: Palettes.first { it.id == DefaultTheme }

private fun scheme(t: PaletteTokens, dark: Boolean): ColorScheme {
    val base = if (dark) darkColorScheme() else lightColorScheme()
    return base.copy(
        // Material's primary is the accent (links, switches, meters, focus); the primary button
        // takes its colours from [primaryButtonColors] instead.
        primary = t.accentInk,
        onPrimary = t.surface,
        primaryContainer = t.accentTint,
        onPrimaryContainer = t.text,
        inversePrimary = t.accent,
        secondary = t.muted,
        onSecondary = t.surface,
        secondaryContainer = t.accentTint,
        onSecondaryContainer = t.text,
        tertiary = t.warn,
        onTertiary = t.surface,
        tertiaryContainer = t.warnTint,
        onTertiaryContainer = t.text,
        background = t.bg,
        onBackground = t.text,
        surface = t.bg,
        onSurface = t.text,
        surfaceVariant = t.surface2,
        onSurfaceVariant = t.muted,
        surfaceTint = Color.Transparent, // a sheet is framed by a hairline, never a tinted surface
        surfaceBright = t.surface,
        surfaceDim = t.bg,
        surfaceContainerLowest = t.surface,
        surfaceContainerLow = t.surface,
        surfaceContainer = t.surface,
        surfaceContainerHigh = t.surface2,
        surfaceContainerHighest = t.surface2,
        outline = t.lineStrong,
        outlineVariant = t.line,
        error = t.err,
        onError = t.surface,
        errorContainer = t.errTint,
        onErrorContainer = t.text,
        scrim = t.shadow,
    )
}

/**
 * Onest for every word: titles bold with a tight tracking, body in the text face, labels (buttons,
 * navigation, badges) the caps role in sentence case and never tracked. Sizes on a 16 sp base.
 */
private val UiTypography = Typography().let { t ->
    fun TextStyle.face(font: FontFamily, weight: Int, size: Int, line: Int, track: Double = 0.0) =
        copy(fontFamily = font, fontWeight = FontWeight(weight), fontSize = size.sp, lineHeight = line.sp, letterSpacing = track.em)
    t.copy(
        displayLarge = t.displayLarge.face(DisplayFont, 700, 40, 44, -0.03),
        displayMedium = t.displayMedium.face(DisplayFont, 700, 36, 40, -0.03),
        displaySmall = t.displaySmall.face(DisplayFont, 700, 32, 36, -0.03),
        headlineLarge = t.headlineLarge.face(DisplayFont, 700, 28, 32, -0.02),
        headlineMedium = t.headlineMedium.face(DisplayFont, 700, 24, 30, -0.02),
        headlineSmall = t.headlineSmall.face(DisplayFont, 700, 22, 28, -0.02),
        titleLarge = t.titleLarge.face(DisplayFont, 700, 22, 28, -0.02),
        titleMedium = t.titleMedium.face(TextFont, 600, 18, 24, -0.01),
        titleSmall = t.titleSmall.face(TextFont, 600, 15, 20),
        bodyLarge = t.bodyLarge.face(TextFont, 400, 16, 24),
        bodyMedium = t.bodyMedium.face(TextFont, 400, 15, 22),
        bodySmall = t.bodySmall.face(TextFont, 400, 13, 18),
        labelLarge = t.labelLarge.face(CapsFont, 600, 14, 20),
        labelMedium = t.labelMedium.face(CapsFont, 500, 13, 16),
        labelSmall = t.labelSmall.face(CapsFont, 500, 12, 16),
    )
}

/** The corner of every control: buttons, chips, badges, fields. Round-ended, echoing the mark's pins. */
val Corner = RoundedCornerShape(percent = 50)

/** The corner of a small part: a cell of a menu, a photo's frame, an inner box. */
val SmallCorner = RoundedCornerShape(9.dp)

/** The corner of a sheet: an answer, a card, the composer, a dialog. Framed by [sheetBorder]. */
val SheetCorner = RoundedCornerShape(14.dp)

/** The person's message: a sheet's corner, in the bubble colours. */
val BubbleCorner = RoundedCornerShape(14.dp)

/** The hairline that frames a sheet. */
val sheetBorder: BorderStroke @Composable get() = BorderStroke(1.dp, tokens.line)

private val UiShapes = Shapes(
    extraSmall = SmallCorner,
    small = SmallCorner,
    medium = SheetCorner,
    large = SheetCorner,
    extraLarge = SheetCorner, // bottom sheets and dialogs: a sheet's corner
)

/**
 * The app's look in [palette]; the system bars take its colours, and their icons are light on a dark
 * palette and dark on a light one (the shell follows the palette, so it is light on a light one).
 */
@Composable
fun BmoeTheme(palette: Palette, content: @Composable () -> Unit) {
    val t = palette.tokens
    val view = LocalView.current
    if (!view.isInEditMode) {
        SideEffect {
            val window = (view.context as? Activity)?.window ?: return@SideEffect
            // The status bar continues the top app bar's shell, the bottom navigation bar the surface.
            window.statusBarColor = t.shell.toArgb()
            window.navigationBarColor = t.surface.toArgb()
            WindowCompat.getInsetsController(window, view).apply {
                isAppearanceLightStatusBars = !palette.dark
                isAppearanceLightNavigationBars = !palette.dark
            }
        }
    }
    CompositionLocalProvider(LocalPalette provides palette) {
        MaterialTheme(
            colorScheme = scheme(t, palette.dark),
            typography = UiTypography,
            shapes = UiShapes,
            content = content,
        )
    }
}

/** The tokens of the palette drawn now, for what Material's colour roles do not name. */
val tokens: PaletteTokens @Composable get() = LocalPalette.current.tokens

/** A figure the engine reports: digits of one width, so a live value does not jitter. */
val FigureStyle: TextStyle @Composable get() = TextStyle(fontFamily = TextFont, fontSize = 14.sp, fontFeatureSettings = "tnum")

/** Code, paths, keys and diffs. */
val CodeStyle: TextStyle @Composable get() = TextStyle(fontFamily = MonoFont, fontSize = 13.sp, lineHeight = 18.sp)

/** The primary button: the one a screen leads with (Send, Load, Apply). */
@Composable
fun primaryButtonColors(): ButtonColors = ButtonDefaults.buttonColors(containerColor = tokens.accentFill, contentColor = tokens.onAccent)

/** Send's colours: the same as [primaryButtonColors], for an icon button. */
@Composable
fun primaryIconButtonColors(): IconButtonColors =
    IconButtonDefaults.filledIconButtonColors(containerColor = tokens.accentFill, contentColor = tokens.onAccent)

/** Every top app bar: the shell, with its words and icons in on-shell. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun shellTopBarColors(): TopAppBarColors = TopAppBarDefaults.topAppBarColors(
    containerColor = tokens.shell,
    scrolledContainerColor = tokens.shell,
    titleContentColor = tokens.onShell,
    navigationIconContentColor = tokens.onShell,
    actionIconContentColor = tokens.onShell,
)

/** A text action on the shell (a top bar's Refresh, Share): on-shell, where the accent would not read. */
@Composable
fun shellActionColors(): ButtonColors = ButtonDefaults.textButtonColors(contentColor = tokens.onShell)

/** The mark drawn for the palette's ground: black on a light one, white on a dark one. */
val logoRes: Int @Composable get() = if (LocalPalette.current.dark) R.drawable.ic_logo_ink else R.drawable.ic_logo

/** The mark beside the wordmark "bigmoe" (design/logo.json) in Onest 800, in [colour] (the shell's words by default). */
@Composable
fun BrandMark(wordmark: Boolean = true, colour: Color = tokens.onShell) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        // The mark sits on the shell, which is dark in the light theme too: its ink follows the shell's
        // own lightness, not the theme's, or the light theme draws a black mark on a black bar.
        val onDark = tokens.shell.luminance() < 0.5f
        val mark = if (onDark) R.drawable.ic_logo_ink else R.drawable.ic_logo
        Icon(painterResource(mark), contentDescription = "BigMoeOnEdge", tint = Color.Unspecified, modifier = Modifier.size(24.dp))
        if (wordmark) {
            Spacer(Modifier.width(8.dp))
            Text(Wordmark.NAME, fontFamily = DisplayFont, fontWeight = FontWeight.ExtraBold, fontSize = 20.sp, letterSpacing = (-0.02).em, color = colour)
        }
    }
}
