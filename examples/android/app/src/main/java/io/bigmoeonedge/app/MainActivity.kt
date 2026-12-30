package io.bigmoeonedge.app

import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp
import androidx.compose.ui.graphics.vector.addPathNodes
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.SolidColor
import android.Manifest
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.List
import androidx.compose.material.icons.filled.Email
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.ui.text.style.TextOverflow
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.compose.runtime.remember
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.core.content.ContextCompat
import io.bigmoeonedge.app.chat.Chat
import io.bigmoeonedge.app.data.AppPrefs
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.engine.onMachine
import io.bigmoeonedge.app.text.Words
import io.bigmoeonedge.app.ui.ChatNav
import io.bigmoeonedge.app.ui.BmoeTheme
import androidx.compose.foundation.layout.Column
import io.bigmoeonedge.app.ui.ChatScreen
import io.bigmoeonedge.app.ui.EngineStatusLine
import io.bigmoeonedge.app.ui.SetupScreen
import io.bigmoeonedge.app.data.Setup
import io.bigmoeonedge.app.ui.MetricsScreen
import io.bigmoeonedge.app.ui.ModelsScreen
import io.bigmoeonedge.app.ui.PlanScreen
import io.bigmoeonedge.app.ui.SettingsScreen
import io.bigmoeonedge.app.ui.rememberImeVisible

/**
 * The app: four screens in the bar over the one engine (chat, machine, models, settings), plus metrics,
 * opened from Settings once its recording is on; each a client of bmoe-server on loopback. The server starts
 * with the app (plain chat: `--chat-only`) and stays up in a foreground service; the model it
 * holds is loaded from Models.
 */
class MainActivity : ComponentActivity() {

    private val requestNotif = registerForActivityResult(ActivityResultContracts.RequestPermission()) { }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestNotif.launch(Manifest.permission.POST_NOTIFICATIONS)
        }
        Chat.init(this)
        Engine.start(this)
        setContent {
            val theme by AppPrefs.theme(this).collectAsStateWithLifecycle()
            BmoeTheme(AppPrefs.paletteFor(theme, isSystemInDarkTheme())) {
                Surface(color = MaterialTheme.colorScheme.background) { Root() }
            }
        }
    }
}

/**
 * Machine's mark: the gauge the web UI's sidebar shows for it (ui/src/components/Icon.svelte, `gauge`),
 * drawn from the same paths with a stroke weighted to sit beside the bar's filled icons.
 */
private val MachineIcon: ImageVector = ImageVector.Builder("machine", 24.dp, 24.dp, 24f, 24f).apply {
    listOf("M4 16a8 8 0 1 1 16 0", "M12 16l3.5-5", "M4 16h2", "M18 16h2").forEach {
        addPath(
            addPathNodes(it), fill = null, stroke = SolidColor(Color.Black), strokeLineWidth = 2f,
            strokeLineCap = StrokeCap.Round, strokeLineJoin = StrokeJoin.Round,
        )
    }
}.build()

/** A screen and the bar item that shows it as current: Metrics has no item of its own, it sits under Settings. */
private enum class Screen(val label: String, val icon: ImageVector?) {
    CHAT("Chat", Icons.Filled.Email),
    /** The plan, shown as the machine it runs on (docs/screens.md, "Wizard (the plan)"). */
    PLAN(Words.t("nav.plan"), MachineIcon),
    MODELS("Models", Icons.AutoMirrored.Filled.List),
    SETTINGS("Settings", Icons.Filled.Settings),
    METRICS("Metrics", null),
    /** The first run: getting a first model onto the phone. Under Models, where it would otherwise be found. */
    SETUP("Get started", null),
}

/** The bar item lit while [this] is shown. */
private val Screen.barItem: Screen get() = when (this) {
    Screen.METRICS -> Screen.SETTINGS
    Screen.SETUP -> Screen.MODELS
    else -> this
}

@Composable
private fun Root() {
    var screen by rememberSaveable { mutableStateOf(Screen.CHAT) }
    // The setting a link points at (the Plan screen, the context warning): Settings lands on it.
    var settingTarget by rememberSaveable { mutableStateOf("") }
    // A setting about how this machine runs the model lives on Machine: a link to one lands on its step there.
    var planTarget by rememberSaveable { mutableStateOf("") }
    val openSetting = { key: String ->
        if (Engine.state.value.params?.firstOrNull { it.key == key }?.onMachine() == true) {
            planTarget = key
            screen = Screen.PLAN
        } else {
            settingTarget = key
            screen = Screen.SETTINGS
        }
    }
    // With nothing on the phone and nothing coming there is nothing to chat with: the first listing of
    // a launch then opens the first run instead. Once: a person who then goes to Chat stays there.
    var firstListingSeen by rememberSaveable { mutableStateOf(false) }
    val models by remember { Engine.state.map { it.models }.distinctUntilChanged() }.collectAsStateWithLifecycle(null)
    LaunchedEffect(models) {
        val m = models ?: return@LaunchedEffect
        if (firstListingSeen) return@LaunchedEffect
        firstListingSeen = true
        if (screen == Screen.CHAT && Setup.firstRun(m.local.size, downloading = m.catalog.any { it.serverStatus == "downloading" })) {
            screen = Screen.SETUP
        }
    }
    // A measurement or a load that starts, from any screen or client, opens the Wizard, where its
    // progress and the plan it runs on are shown (as on every UI). The first run keeps its own steps.
    val starts by remember { Engine.state.map { it.starts }.distinctUntilChanged() }.collectAsStateWithLifecycle(0)
    // Only a start seen after this screen was composed: one counted before (a rotation, a return to
    // the app) has already been shown.
    var startsSeen by rememberSaveable { mutableStateOf(Engine.state.value.starts) }
    LaunchedEffect(starts) {
        if (starts > startsSeen && screen != Screen.SETUP) screen = Screen.PLAN
        startsSeen = starts
    }
    // While the keyboard is up the window is resized above it, and the bars would ride on top of it,
    // taking the room the field being typed into needs (and covering a screen's own button). Nobody
    // switches screens mid-sentence: the bars step aside and come back when the keyboard goes.
    val typing = rememberImeVisible()
    // Back returns to the conversation before it leaves the app: without this, the Back that closes the
    // keyboard after a value is typed, made once too often, put the app away as if it had closed.
    // The first run keeps the system's Back, and Metrics has its own.
    BackHandler(enabled = screen != Screen.CHAT && screen != Screen.SETUP) { screen = Screen.CHAT }

    Scaffold(
        bottomBar = {
            // The status line sits on every screen, above the bar a thumb reaches: one place, one look.
            if (!typing) Column {
                EngineStatusLine(onChat = screen == Screen.CHAT, onOpenModels = { screen = Screen.MODELS }, onOpenSetting = openSetting)
                NavigationBar {
                    Screen.values().forEach { s ->
                        val icon = s.icon ?: return@forEach
                        NavigationBarItem(
                            selected = screen.barItem == s,
                            onClick = { screen = s },
                            icon = { Icon(icon, contentDescription = s.label) },
                            label = { Text(s.label, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                        )
                    }
                }
            }
        },
    ) { padding ->
        val m = Modifier.padding(padding)
        when (screen) {
            Screen.CHAT -> ChatScreen(
                m,
                ChatNav(
                    openModels = { screen = Screen.MODELS }, openSetting = openSetting,
                    openPlan = { screen = Screen.PLAN }, openMetrics = { screen = Screen.METRICS },
                ),
            )
            Screen.MODELS -> ModelsScreen(m, onOpenChat = { screen = Screen.CHAT })
            Screen.PLAN -> PlanScreen(
                m, onOpenSetting = openSetting, onOpenModels = { screen = Screen.MODELS },
                target = planTarget, onLanded = { planTarget = "" },
            )
            Screen.SETTINGS -> SettingsScreen(
                m, target = settingTarget, onLanded = { settingTarget = "" }, onOpenMetrics = { screen = Screen.METRICS },
                onOpenMachine = { screen = Screen.PLAN },
            )
            Screen.METRICS -> MetricsScreen(m, onBack = { screen = Screen.SETTINGS })
            Screen.SETUP -> SetupScreen(m, onOpenChat = { screen = Screen.CHAT }, onOpenModels = { screen = Screen.MODELS })
        }
    }
}
