package io.bigmoeonedge.app.data

import android.content.Context
import io.bigmoeonedge.app.ui.DefaultTheme
import io.bigmoeonedge.app.ui.Palette
import io.bigmoeonedge.app.ui.Palettes
import io.bigmoeonedge.app.ui.SystemDarkPalette
import io.bigmoeonedge.app.ui.SystemLightPalette
import io.bigmoeonedge.app.ui.paletteById
import java.security.SecureRandom
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow

/**
 * The few settings that are the app's and not the engine's. Every engine tunable lives in the
 * server's layered settings and is rendered from its parameter table; what is here is how this
 * app runs the server (whether it listens on the network, with which key) and what it records.
 */
object AppPrefs {
    private const val FILE = "bmoe_app"

    /** Let the server listen on every interface, with the key, so other devices can use it. */
    fun shareOnNetwork(ctx: Context): Boolean = prefs(ctx).getBoolean("share", false)
    fun setShareOnNetwork(ctx: Context, on: Boolean) = prefs(ctx).edit().putBoolean("share", on).apply()

    /**
     * The port the person chose for the server, 0 for the server's own default. A preference, not a
     * promise: the server moves past it when another program holds it (engine/ListenPort.kt).
     */
    fun port(ctx: Context): Int = prefs(ctx).getInt("port", 0)
    fun setPort(ctx: Context, port: Int) = prefs(ctx).edit().putInt("port", port).apply()

    /**
     * The key clients send as a bearer token when the server is shared. Generated once per install,
     * random, and shown in Settings; a new one is one tap away. Never sent anywhere by the app.
     */
    fun apiKey(ctx: Context): String {
        prefs(ctx).getString("api_key", null)?.let { return it }
        return regenerateApiKey(ctx)
    }

    fun regenerateApiKey(ctx: Context): String {
        val alphabet = "abcdefghjkmnpqrstuvwxyz23456789" // no look-alikes: a key is read off a screen
        val rnd = SecureRandom()
        val key = buildString { repeat(24) { append(alphabet[rnd.nextInt(alphabet.length)]) } }
        prefs(ctx).edit().putString("api_key", key).apply()
        return key
    }

    /**
     * Write one per-token CSV per loaded session and offer the Metrics screen (from Settings). Off
     * until asked for: a chat app records nothing by default, and the screen is a measuring tool.
     */
    fun metricsCsv(ctx: Context): Boolean = prefs(ctx).getBoolean("metrics_csv", false)
    fun setMetricsCsv(ctx: Context, on: Boolean) = prefs(ctx).edit().putBoolean("metrics_csv", on).apply()

    /** The theme that follows the system: [SystemLightPalette] by day, [SystemDarkPalette] by night. */
    const val SYSTEM_THEME = "system"

    /** The themes the app offers, as stored values: the system's, then every palette in its order. */
    val THEMES: List<String> get() = listOf(SYSTEM_THEME) + Palettes.map { it.id }

    /**
     * The values earlier builds stored, before there were palettes: what each became. Light and dark
     * are the palettes the system's own appearances pick, so a person who chose one keeps its look.
     */
    private val LEGACY_THEMES = mapOf("light" to SystemLightPalette, "dark" to SystemDarkPalette)

    /** A stored theme, migrated from an earlier build's value; [DefaultTheme] for none or one this build does not know. */
    fun themeOf(stored: String?): String {
        val v = stored?.let { LEGACY_THEMES[it] ?: it }
        return v?.takeIf { it in THEMES } ?: DefaultTheme
    }

    /** The palette [theme] draws, given whether the system asks for dark. */
    fun paletteFor(theme: String, systemDark: Boolean): Palette =
        paletteById(if (theme == SYSTEM_THEME) (if (systemDark) SystemDarkPalette else SystemLightPalette) else theme)

    // Observed, not just read: a choice made in Settings redraws the whole app at once.
    private val theme = MutableStateFlow("")

    /** The theme chosen on this phone (system or a palette's id), followed as it changes. */
    fun theme(ctx: Context): StateFlow<String> {
        if (theme.value.isEmpty()) {
            val stored = prefs(ctx).getString("theme", null)
            theme.value = themeOf(stored)
            // An earlier build's value is rewritten once, so the migration is not redone on every launch.
            if (stored != null && stored != theme.value) prefs(ctx).edit().putString("theme", theme.value).apply()
        }
        return theme
    }
    fun setTheme(ctx: Context, value: String) {
        val v = themeOf(value)
        prefs(ctx).edit().putString("theme", v).apply()
        theme.value = v
    }

    /** The load whose context warning was dismissed on this phone, or "": one at a time is enough. */
    fun ctxWarningDismissed(ctx: Context): String = prefs(ctx).getString("ctx_warning_dismissed", null) ?: ""
    fun setCtxWarningDismissed(ctx: Context, key: String) = prefs(ctx).edit().putString("ctx_warning_dismissed", key).apply()

    /** Free the model after this long with no generation; the next message reloads it. */
    const val IDLE_UNLOAD_MINUTES = 10

    private fun prefs(ctx: Context) = ctx.getSharedPreferences(FILE, Context.MODE_PRIVATE)
}
