package io.bigmoeonedge.app

import io.bigmoeonedge.app.text.Words
import io.bigmoeonedge.app.data.AppPrefs
import io.bigmoeonedge.app.ui.DefaultTheme
import io.bigmoeonedge.app.ui.Palettes
import io.bigmoeonedge.app.ui.SystemDarkPalette
import io.bigmoeonedge.app.ui.SystemLightPalette
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** The theme choice: System, then every palette the design generates, and what each draws. */
class AppPrefsTest {
    @Test
    fun theChoicesAreSystemThenEveryPalette() {
        assertEquals(listOf(AppPrefs.SYSTEM_THEME) + Palettes.map { it.id }, AppPrefs.THEMES)
        assertTrue(DefaultTheme in AppPrefs.THEMES)
    }

    @Test
    fun anUnknownOrMissingThemeIsTheDefault() {
        assertEquals(DefaultTheme, AppPrefs.themeOf(null))
        assertEquals(DefaultTheme, AppPrefs.themeOf("sepia"))
        Palettes.forEach { assertEquals(it.id, AppPrefs.themeOf(it.id)) }
        assertEquals(AppPrefs.SYSTEM_THEME, AppPrefs.themeOf(AppPrefs.SYSTEM_THEME))
    }

    @Test
    fun anEarlierBuildsLightAndDarkBecomeTheSystemsPalettes() {
        assertEquals(SystemLightPalette, AppPrefs.themeOf("light"))
        assertEquals(SystemDarkPalette, AppPrefs.themeOf("dark"))
    }

    @Test
    fun systemFollowsTheDeviceAndAPaletteOverridesIt() {
        assertEquals(SystemDarkPalette, AppPrefs.paletteFor(AppPrefs.SYSTEM_THEME, true).id)
        assertEquals(SystemLightPalette, AppPrefs.paletteFor(AppPrefs.SYSTEM_THEME, false).id)
        Palettes.forEach { p ->
            assertEquals(p.id, AppPrefs.paletteFor(p.id, true).id)
            assertEquals(p.id, AppPrefs.paletteFor(p.id, false).id)
        }
    }

    @Test
    fun everyPaletteHasAName() {
        val missing = Palettes.map { it.id }.filter { Words.t("settings.theme.${it}") == "settings.theme.${it}" }
        assertTrue("palettes with no settings.theme.<id> in en.ts: $missing", missing.isEmpty())
    }
}
