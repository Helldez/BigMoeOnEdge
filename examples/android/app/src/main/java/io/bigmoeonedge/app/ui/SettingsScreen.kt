package io.bigmoeonedge.app.ui

import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.relocation.BringIntoViewRequester
import androidx.compose.foundation.relocation.bringIntoViewRequester
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Check
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.platform.LocalClipboardManager
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.text.Words
import io.bigmoeonedge.app.data.AppPrefs
import io.bigmoeonedge.app.engine.ConfigState
import io.bigmoeonedge.app.engine.ContextWarning
import io.bigmoeonedge.app.engine.contextWarning
import io.bigmoeonedge.app.engine.text
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.engine.ParamSpec
import io.bigmoeonedge.app.engine.UpdateInfo
import io.bigmoeonedge.app.engine.LanAddress
import io.bigmoeonedge.app.engine.ListenPort
import io.bigmoeonedge.app.engine.PlanDecision
import io.bigmoeonedge.app.engine.automaticNow
import io.bigmoeonedge.app.engine.choiceOf
import io.bigmoeonedge.app.engine.choiceValues
import io.bigmoeonedge.app.engine.withBackend
import io.bigmoeonedge.app.engine.multiSelected
import io.bigmoeonedge.app.engine.multiValue
import io.bigmoeonedge.app.engine.ValueSource
import io.bigmoeonedge.app.engine.differsFromPlan
import io.bigmoeonedge.app.engine.paramValueFromText
import io.bigmoeonedge.app.engine.paramValueText
import io.bigmoeonedge.app.engine.setByYou
import io.bigmoeonedge.app.engine.resettableKeys
import io.bigmoeonedge.app.engine.advancedCards
import io.bigmoeonedge.app.engine.settingsCards
import io.bigmoeonedge.app.engine.onMachine
import io.bigmoeonedge.app.engine.valueSource
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/** The open state's keys for the app's own sections: never a group of the table, whose keys are the engine's. */
private const val APP_SECTION = " app"
private const val SHARE_SECTION = " share"
private const val LOOK_SECTION = " appearance"
private const val MINE_SECTION = " mine"
private const val ADVANCED_SECTION = " advanced"
private fun advancedCard(group: String) = " advanced:$group"

/**
 * Settings, rendered from the engine's parameter table (`GET /api/params`) and nothing else: one
 * card per group in the table's order listing the rows the table offers a form (docs/screens.md,
 * "Settings"). The groups, rows, types, bounds and help all come from the
 * engine, so a knob added there appears here with no app change. Values live in the server's
 * layers; a value set here is the person's and a plan never overrides it. [target] is a parameter a
 * link points at (the Plan screen, the context warning): the page lands on that row and calls
 * [onLanded]. The few settings that are this app's own close the page, and with the metrics switch
 * on, [onOpenMetrics] is one tap from here.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun SettingsScreen(
    modifier: Modifier = Modifier,
    target: String = "",
    onLanded: () -> Unit = {},
    onOpenMetrics: () -> Unit = {},
    onOpenMachine: () -> Unit = {},
) {
    val context = LocalContext.current
    val engine by Engine.state.collectAsStateWithLifecycle()
    val scope = rememberCoroutineScope()
    val snackbar = remember { SnackbarHostState() }
    // Open state per card, by group: every card starts folded, so the page opens as a short list of
    // what can be set and a person opens the one they came for.
    var openCards by remember { mutableStateOf(mapOf<String, Boolean>()) }
    var landedOn by remember { mutableStateOf("") }
    // Where the link landed: "Set by you" for a value the person set, else the row's group.
    var landedMine by remember { mutableStateOf(false) }
    // A link from inside this screen (the context line under "Serve on the network") lands the same way.
    var jump by remember { mutableStateOf("") }
    val landing = target.ifEmpty { jump }
    var confirmReset by remember { mutableStateOf(false) }

    fun set(key: String, value: Any?) = scope.launch {
        ConfigSaves.save(mapOf(key to value)).onFailure { snackbar.showSnackbar(failed(Words.t("settings.saveFailed"), it)) }
    }
    fun reset(keys: List<String>) = scope.launch {
        ConfigSaves.save(emptyMap(), keys).onFailure { snackbar.showSnackbar(failed(Words.t("settings.saveFailed"), it)) }
    }

    val params = engine.params
    val cfg = engine.config
    // A path is set at launch, not over the API: only a read-only group's (chosen on Models) is shown.
    val settable = remember(params) { params?.filter { it.type != "path" || it.groupReadOnly } }

    // A link to one setting lands on it: its card opened ("Set by you" for a value the person set;
    // else its group's card, under Advanced settings for a row the form leaves to the plan); the row
    // itself scrolls into view. Once per link, so editing another field afterwards does not jump back.
    LaunchedEffect(landing, settable, cfg != null) {
        if (landing.isEmpty() || settable == null || cfg == null) return@LaunchedEffect
        val spec = settable.firstOrNull { it.key == landing }
        onLanded()
        jump = ""
        if (spec == null) return@LaunchedEffect
        landedMine = !spec.groupReadOnly && spec.key in cfg.userKeys
        openCards = openCards + when {
            landedMine -> mapOf(MINE_SECTION to true)
            spec.form || spec.groupReadOnly -> mapOf(spec.group to true)
            else -> mapOf(ADVANCED_SECTION to true, advancedCard(spec.group) to true)
        }
        landedOn = spec.key
    }

    Scaffold(
        modifier = modifier,
        topBar = { TopAppBar(title = { Text(Words.t("nav.settings")) }, actions = { SavingNote(Modifier.padding(end = 16.dp)) }, navigationIcon = { Box(Modifier.padding(start = 16.dp)) { BrandMark(wordmark = false) } }, colors = shellTopBarColors()) },
        snackbarHost = { SnackbarHost(snackbar) },
    ) { padding ->
        Column(
            Modifier.padding(padding).fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            // First, because it is the one setting that reaches past this phone; its header says the state
            // with the card folded.
            val ctx = contextWarning(engine.info?.model.takeIf { engine.serverUp && engine.info?.ready == true }, params)
            ShareSection(openCards[SHARE_SECTION] == true, { openCards = openCards + (SHARE_SECTION to it) }, engine.port, ctx) { jump = it }
            val lookOpen = openCards[LOOK_SECTION] == true
            FoldCard("Appearance", "", lookOpen, onToggle = { openCards = openCards + (LOOK_SECTION to !lookOpen) }) {
                Appearance()
            }
            if (cfg != null && engine.ready && (cfg.reloadRequired || cfg.reloadKeys.isNotEmpty())) {
                ElevatedCard(Modifier.fillMaxWidth()) {
                    Row(Modifier.padding(12.dp), verticalAlignment = Alignment.CenterVertically) {
                        Text(Words.t("settings.reloadNeeded"), fontSize = 13.sp, modifier = Modifier.weight(1f))
                        TextButton(
                            shape = Corner, enabled = cfg.valid,
                            onClick = { scope.launch { Engine.load(null).onFailure { snackbar.showSnackbar(failed(Words.t("settings.reloadFailed"), it)) } } },
                        ) { Text(Words.t("settings.reload")) }
                    }
                }
            }
            if (cfg != null && !cfg.valid) {
                Text("This configuration does not validate: ${cfg.error}. Loading a model is refused until it is fixed.", color = MaterialTheme.colorScheme.error, fontSize = 13.sp)
            }

            // While the engine restarts (a sharing change, a new key) the rows stay where they are, so the
            // page keeps its length and its scroll; a line above says why a change waits.
            if (!engine.serverUp) {
                Text(
                    if (params != null) "The engine is restarting; changes apply once it is back." else "The engine is not running.",
                    color = if (params != null) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.error,
                    fontSize = 13.sp,
                )
            }
            when {
                settable == null || cfg == null -> if (engine.serverUp) Text("Waiting for the engine…", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                else -> {
                    val decisions = remember(cfg.plan) { cfg.plan.orEmpty().associateBy { it.knob } }
                    val mine = remember(settable, cfg) { setByYou(settable, cfg) }
                    val cards = remember(settable, mine) { settingsCards(settable, mine = mine.map { it.key }.toSet()) }
                    // Everything else a client may set, behind one fold and cut into the same groups: the plan
                    // sets these, and a person who wants to choose (the devices that run the prompt and the
                    // answer, the cache, the reads) finds them all here.
                    val advanced = remember(settable, mine) { advancedCards(settable, mine.map { it.key }.toSet()) }
                    val resettable = remember(settable, cfg) { resettableKeys(cfg.userKeys, cfg.launchKeys, settable) }

                    if (resettable.isNotEmpty()) {
                        TextButton(shape = Corner, onClick = { confirmReset = true }, contentPadding = PaddingValues(horizontal = 0.dp)) {
                            Text("Reset all my values (${resettable.size})", fontSize = 13.sp)
                        }
                    }
                    if (confirmReset) {
                        AlertDialog(
                            onDismissRequest = { confirmReset = false },
                            title = { Text("Reset all your values?") },
                            text = {
                                Text(
                                    "Your ${resettable.size} ${if (resettable.size == 1) "value goes" else "values go"} back to the engine's " +
                                        "default, or to the plan's where it decided one. What the engine was launched with and the model stay.",
                                    fontSize = 13.sp,
                                )
                            },
                            confirmButton = { TextButton(shape = Corner, onClick = { confirmReset = false; reset(resettable) }) { Text("Reset") } },
                            dismissButton = { TextButton(shape = Corner, onClick = { confirmReset = false }) { Text("Keep") } },
                        )
                    }

                    // Every value the person set, on the form or off it, in one card and only there: nothing
                    // they set is out of sight, each has its way back, and a reset returns it to its group.
                    if (mine.isNotEmpty()) {
                        val open = openCards[MINE_SECTION] == true
                        FoldCard("Set by you, ${mine.size}", "", open, onToggle = { openCards = openCards + (MINE_SECTION to !open) }) {
                            mine.forEach { spec ->
                                ParamRow(
                                    spec, cfg, decisions[spec.key], readOnly = false, landing = landedMine && spec.key == landedOn,
                                    onSet = { set(spec.key, it) }, onReset = { reset(listOf(spec.key)) },
                                )
                            }
                        }
                    }
                    cards.forEach { c ->
                        val open = openCards[c.group] == true
                        FoldCard(c.label, c.help, open, onToggle = { openCards = openCards + (c.group to !open) }) {
                            c.params.forEach { spec ->
                                ParamRow(
                                    spec, cfg, decisions[spec.key], readOnly = c.readOnly, landing = !landedMine && spec.key == landedOn,
                                    onSet = { set(spec.key, it) }, onReset = { reset(listOf(spec.key)) },
                                )
                            }
                        }
                    }
                    // How this machine runs the model is set on Machine, beside the plan that chooses it.
                    if (settable.any { it.onMachine() }) {
                        BmoeCard(Modifier.clickable(onClick = onOpenMachine), padding = 12.dp) {
                            Row(verticalAlignment = Alignment.CenterVertically) {
                                Text(Words.t("settings.onMachine"), fontWeight = FontWeight.Bold, fontSize = 15.sp, modifier = Modifier.weight(1f))
                                Text(Words.t("settings.onMachine.open") + " >", fontSize = 13.sp, color = MaterialTheme.colorScheme.primary)
                            }
                            Hint(Words.t("settings.onMachine.help"))
                        }
                    }
                    if (advanced.isNotEmpty()) {
                        val advOpen = openCards[ADVANCED_SECTION] == true
                        FoldCard(
                            "Advanced settings, ${advanced.sumOf { it.params.size }}",
                            Words.t("settings.advanced.help"),
                            advOpen, onToggle = { openCards = openCards + (ADVANCED_SECTION to !advOpen) },
                        ) {
                            advanced.forEach { c ->
                                val key = advancedCard(c.group)
                                val open = openCards[key] == true
                                FoldCard(c.label, c.help, open, onToggle = { openCards = openCards + (key to !open) }) {
                                    c.params.forEach { spec ->
                                        ParamRow(
                                            spec, cfg, decisions[spec.key], readOnly = false, landing = !landedMine && spec.key == landedOn,
                                            onSet = { set(spec.key, it) }, onReset = { reset(listOf(spec.key)) }, showLevel = true,
                                        )
                                    }
                                }
                            }
                        }
                    }
                }
            }

            HorizontalDivider(color = tokens.line)
            val appOpen = openCards[APP_SECTION] == true
            FoldCard("This app", "How this phone runs the engine.", appOpen, onToggle = { openCards = openCards + (APP_SECTION to !appOpen) }) {
                AppSettings(engine.serverUp)
            }
            // Always here, on every front-end: a switch elsewhere hid it, and the person could not find it (#465).
            BmoeCard(Modifier.clickable(onClick = onOpenMetrics), padding = 12.dp) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("Metrics", fontWeight = FontWeight.Bold, fontSize = 15.sp, color = MaterialTheme.colorScheme.primary, modifier = Modifier.weight(1f))
                    Text(">", color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                Hint("The live figures of the current answer, and the CSV recording.")
            }
            if (io.bigmoeonedge.app.BuildConfig.RELEASE_UPDATES) Updates(engine.serverUp)
            engine.info?.let { Text("Engine ${it.version}", fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant) }
            Spacer(Modifier.height(24.dp))
        }
    }
}

/** A box that folds: its title, a [status] beside it and its help line always, its content once opened. */
@Composable
private fun FoldCard(
    title: String,
    help: String,
    open: Boolean,
    onToggle: () -> Unit,
    status: (@Composable () -> Unit)? = null,
    content: @Composable ColumnScope.() -> Unit,
) {
    BmoeCard(padding = 12.dp) {
        Column(Modifier.fillMaxWidth().clickable(onClick = onToggle)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(title, fontWeight = FontWeight.Bold, fontSize = 15.sp, color = MaterialTheme.colorScheme.primary, modifier = Modifier.weight(1f))
                status?.let { Spacer(Modifier.width(8.dp)); it() }
                Spacer(Modifier.width(8.dp))
                Text(if (open) "v" else ">", color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            if (help.isNotEmpty()) Hint(help)
        }
        if (open) content()
    }
}

/**
 * Serve on the network: the switch, and once on, what a client on another device needs (the
 * address with the port the server took, the key, the context a client asks for), the port the
 * person prefers, and what sharing costs (the traffic is in clear). The header says the state with
 * the card folded, so whether the phone is reachable is never hidden.
 */
@Composable
private fun ShareSection(open: Boolean, onOpen: (Boolean) -> Unit, port: Int?, ctx: ContextWarning?, onRaise: (String) -> Unit) {
    val context = LocalContext.current
    val clipboard = LocalClipboardManager.current
    var share by remember { mutableStateOf(AppPrefs.shareOnNetwork(context)) }
    var key by remember { mutableStateOf(AppPrefs.apiKey(context)) }
    var showKey by remember { mutableStateOf(false) }
    // The phone's own address on this network, followed as the network changes (only while shared):
    // what a client types, not a placeholder to work out.
    var lan by remember { mutableStateOf(emptyList<String>()) }
    if (share) {
        DisposableEffect(Unit) {
            lan = LanAddress.current(context)
            onDispose(LanAddress.watch(context) { lan = it })
        }
    }
    val first = lan.firstOrNull()
    // Said while folded too: that this phone is a server other devices and apps may use is the
    // card's point, not a detail behind it.
    FoldCard(
        Words.t("network.title"), Words.t("network.help"), open, onToggle = { onOpen(!open) },
        status = {
            val (text, colour) = when {
                !share -> "Off" to MaterialTheme.colorScheme.onSurfaceVariant
                first == null -> "On, not on a network" to warnColor()
                port == null -> "On, starting" to MaterialTheme.colorScheme.onSurfaceVariant
                else -> "On, ${LanAddress.address(first, port)}" to MaterialTheme.colorScheme.onSurfaceVariant
            }
            Text(text, fontSize = 12.sp, color = colour, maxLines = 1)
        },
    ) {
        SwitchRow(
            Words.t("network.title"),
            "Other devices on this network use this phone's engine as an OpenAI-compatible server. Changing this restarts the engine.",
            share,
        ) { on ->
            share = on
            AppPrefs.setShareOnNetwork(context, on)
            Engine.restart(context)
        }
        if (!share) return@FoldCard
        Text("Address", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        if (lan.isEmpty()) {
            Text(
                "Not on a Wi-Fi or Ethernet network: no other device can reach the engine until the phone joins one.",
                fontSize = 12.sp, color = warnColor(),
            )
        }
        if (port == null && lan.isNotEmpty()) Hint("The engine is starting; its address appears once it listens.")
        if (port != null) lan.forEach { ip ->
            val address = LanAddress.address(ip, port)
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(address, fontFamily = MonoFont, fontSize = 15.sp, modifier = Modifier.weight(1f))
                TextButton(shape = Corner, onClick = { clipboard.setText(AnnotatedString(address)) }) { Text("Copy") }
            }
        }
        Text("API key", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        // Masked: the screen may be seen or recorded, and the key is what lets a device in. On its
        // own full-width line, wrapping if it must: a key cut short is copied by hand short and
        // answered 401. Shown in blocks of four to read it off; the text is not selectable, and Copy
        // copies the raw key.
        Text(
            (if (showKey) key else "•".repeat(key.length)).chunked(4).joinToString(" "),
            fontFamily = MonoFont, fontSize = 15.sp, modifier = Modifier.fillMaxWidth(),
        )
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            TextButton(shape = Corner, onClick = { showKey = !showKey }) { Text(if (showKey) "Hide" else "Show") }
            TextButton(shape = Corner, onClick = { clipboard.setText(AnnotatedString(key)) }) { Text("Copy") }
            TextButton(shape = Corner, onClick = { key = AppPrefs.regenerateApiKey(context); Engine.restart(context) }) { Text("New key") }
        }
        if (first != null && port != null) Hint("In a client: base URL ${LanAddress.url(first, port)}, and the key above.")
        PortField(port)
        // Where the clients are switched on, what they need: said here whether or not the status
        // line's warning was dismissed.
        if (ctx?.short == true) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(ctx.text(), fontSize = 12.sp, color = warnColor(), modifier = Modifier.weight(1f))
                TextButton(shape = Corner, onClick = { onRaise(ctx.key) }) { Text("Raise ${ctx.label}") }
            }
        }
        Text("Prompts and answers cross the network unencrypted: use it on a network you trust.", fontSize = 12.sp, color = warnColor())
    }
}

/**
 * The port the person prefers for the server, empty for the server's own default. Applied by
 * restarting the engine; the server moves past a port another program holds, and the field then says
 * where it went, so a client set up for the chosen port is pointed at the one in use.
 */
@Composable
private fun PortField(listening: Int?) {
    val context = LocalContext.current
    var chosen by remember { mutableStateOf(AppPrefs.port(context)) }
    var text by remember { mutableStateOf(if (chosen > 0) chosen.toString() else "") }
    var error by remember { mutableStateOf<String?>(null) }
    fun commit() {
        val p = ListenPort.chosen(text)
        if (p == null) {
            error = "a port from ${ListenPort.MIN} to ${ListenPort.MAX}, or empty for the default"
            return
        }
        error = null
        if (p == chosen) return
        chosen = p
        AppPrefs.setPort(context, p)
        Engine.restart(context)
    }
    val hint = error ?: when {
        listening == null -> null
        chosen > 0 && listening != chosen -> "Port $chosen is in use, so the engine is on $listening."
        else -> "The engine listens on port $listening. Changing it restarts the engine."
    }
    OutlinedTextField(
        value = text,
        onValueChange = { text = it; error = null },
        label = { Text("Port") },
        placeholder = { Text("Default") },
        isError = error != null,
        supportingText = hint?.let { { Text(it) } },
        singleLine = true,
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number, imeAction = ImeAction.Done),
        keyboardActions = KeyboardActions(onDone = { commit() }),
        modifier = Modifier.fillMaxWidth().onFocusChanged { if (!it.isFocused) commit() },
    )
}

/**
 * Updates, as on every front-end: nothing checks in the background, the button asks the server to
 * read the signed release feed. A newer release opens its page, where the APK is installed over
 * this one (the release key is the same every time, so models and settings stay).
 */
@Composable
private fun Updates(serverUp: Boolean) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var info by remember { mutableStateOf<UpdateInfo?>(null) }
    var checking by remember { mutableStateOf(false) }
    var error by remember { mutableStateOf("") }
    BmoeCard(padding = 12.dp) {
        Text("Updates", fontWeight = FontWeight.Bold, fontSize = 15.sp, color = MaterialTheme.colorScheme.primary)
        val i = info
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Column(Modifier.weight(1f)) {
                if (i == null) {
                    Hint("Nothing checks in the background. Check when you want to.")
                } else {
                    Text("This is version ${i.current}", fontSize = 13.sp)
                    Text(if (i.available) "Version ${i.latest} is available." else "It is the latest.", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
            OutlinedButton(
                shape = Corner,
                enabled = serverUp && !checking,
                onClick = {
                    checking = true
                    error = ""
                    scope.launch {
                        Engine.checkUpdate().onSuccess { info = it }.onFailure { error = it.message ?: "no answer" }
                        checking = false
                    }
                },
            ) { Text(if (checking) "Checking…" else "Check for updates") }
        }
        val page = i?.releasePage
        if (i != null && i.available && page != null) {
            Button(shape = Corner, colors = primaryButtonColors(), modifier = Modifier.fillMaxWidth(), onClick = {
                runCatching {
                    context.startActivity(android.content.Intent(android.content.Intent.ACTION_VIEW, android.net.Uri.parse(page)))
                }
            }) { Text("Get version ${i.latest}") }
            Hint("Download the APK from the release page and install it over this one: your models and settings stay.")
        }
        if (error.isNotEmpty()) Text("The check did not work. Check the connection and try again: $error", fontSize = 12.sp, color = warnColor())
        if (!serverUp) Hint("The engine checks for updates: start it first.")
    }
}

/** How the app looks: the theme (System, or one palette), applied at once. */
@Composable
private fun Appearance() {
    val context = LocalContext.current
    val theme by AppPrefs.theme(context).collectAsStateWithLifecycle()
    Column(Modifier.fillMaxWidth().padding(vertical = 4.dp).selectableGroup(), verticalArrangement = Arrangement.spacedBy(2.dp)) {
        Text(Words.t("settings.theme"), fontSize = 15.sp)
        Hint(Words.t("settings.theme.help", "light" to paletteName(SystemLightPalette), "dark" to paletteName(SystemDarkPalette)))
        AppPrefs.THEMES.forEach { value ->
            val label = if (value == AppPrefs.SYSTEM_THEME) Words.t("settings.theme.system") else paletteName(value)
            Row(
                Modifier.fillMaxWidth().heightIn(min = 44.dp)
                    .selectable(selected = theme == value, role = Role.RadioButton, onClick = { AppPrefs.setTheme(context, value) }),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                RadioButton(selected = theme == value, onClick = null)
                if (value == AppPrefs.SYSTEM_THEME) {
                    Row { Swatch(paletteById(SystemLightPalette)); Swatch(paletteById(SystemDarkPalette)) }
                } else {
                    Swatch(paletteById(value))
                }
                Text(label, style = MaterialTheme.typography.bodyLarge)
            }
        }
    }
}

/** A palette at a glance: its desk with its accent on it, framed by the current palette's edge. */
@Composable
private fun Swatch(p: Palette) {
    Box(
        Modifier.size(22.dp).background(p.tokens.bg).border(1.dp, tokens.lineStrong),
        contentAlignment = Alignment.Center,
    ) { Box(Modifier.size(8.dp).background(p.tokens.accent)) }
}

/** The engine process: the settings that are this app's own besides sharing and appearance. */
@Composable
private fun AppSettings(serverUp: Boolean) {
    val context = LocalContext.current
    Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        OutlinedButton(shape = Corner, onClick = { Engine.stop(context) }, enabled = serverUp, modifier = Modifier.weight(1f)) { Text("Stop engine") }
        OutlinedButton(shape = Corner, onClick = { Engine.start(context) }, enabled = !serverUp, modifier = Modifier.weight(1f)) { Text("Start engine") }
    }
}

/**
 * One parameter: its label, the control its type asks for, one chip for where its value came from,
 * and the way back (to the plan's value or the default). A row a link [landing] on scrolls into view,
 * is outlined, and its field takes the focus.
 */
@OptIn(ExperimentalFoundationApi::class)
@Composable
internal fun ParamRow(
    spec: ParamSpec,
    cfg: ConfigState,
    decision: PlanDecision?,
    readOnly: Boolean,
    landing: Boolean,
    onSet: (Any?) -> Unit,
    onReset: () -> Unit,
    // Say when the row is experimental or a debug aid (Advanced settings, where those rows live).
    showLevel: Boolean = false,
) {
    val value = cfg.value(spec.key)
    val mine = spec.key in cfg.userKeys
    val source = valueSource(mine, decision)
    val planOffer = mine && differsFromPlan(value, decision)
    val bring = remember { BringIntoViewRequester() }
    val focus = remember { FocusRequester() }
    LaunchedEffect(landing) {
        if (!landing) return@LaunchedEffect
        delay(100) // the card and fold this row sits in were opened in the same frame: let them lay out
        bring.bringIntoView()
        if (!readOnly && spec.type != "bool" && spec.type != "choice") runCatching { focus.requestFocus() }
    }
    var mod = Modifier.fillMaxWidth().bringIntoViewRequester(bring)
    if (landing) mod = mod.border(1.dp, tokens.accent, SmallCorner).padding(6.dp)
    Column(mod, verticalArrangement = Arrangement.spacedBy(2.dp)) {
        when {
            readOnly -> {
                Text(spec.label, fontSize = 15.sp)
                Text(paramValueText(value).substringAfterLast('/').ifEmpty { "none" }, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            spec.type == "bool" -> SwitchRow(spec.label, null, value == true) { onSet(it) }
            spec.type == "choice" && spec.automatic && spec.multiple -> {
                // The cards the answer is written on, ticked together. Automatic ticked leaves them to
                // the plan and shows what it holds; unticked, they are the person's, from what was in force.
                val now = automaticNow(spec, value, decision)
                val auto = spec.automaticLabel.ifEmpty { "Automatic" }
                val ticked = multiSelected(spec, value)
                Text(spec.label, fontSize = 15.sp)
                TickRow(if (!mine && now.isNotEmpty()) "$auto (now: $now)" else auto, !mine, true) { on ->
                    if (on) onReset() else onSet(multiValue(spec, ticked))
                }
                spec.choices.forEach { (v, label) ->
                    val mineValues = choiceValues(spec, v)
                    val on = mineValues.any { it in ticked }
                    TickRow(label, on, mine) { tick ->
                        onSet(multiValue(spec, if (tick) ticked + v else ticked.filter { it !in mineValues && it != v }))
                    }
                    ChoiceExtras(spec, v, if (on && mine) mineValues.firstOrNull { it in ticked } else null) { to ->
                        onSet(multiValue(spec, withBackend(spec, ticked, v, to)))
                    }
                }
                if (mine && ticked.isEmpty() && spec.emptyLabel.isNotEmpty()) Hint(spec.emptyLabel)
            }
            spec.type == "choice" && spec.automatic -> {
                // "Automatic" first, selected until the person sets a value; taking it removes theirs.
                val now = automaticNow(spec, value, decision)
                val auto = spec.automaticLabel.ifEmpty { "Automatic" }
                val text = paramValueText(value)
                val chosen = if (mine) choiceOf(spec, text) else null
                val options = buildList {
                    add(null to (if (!mine && now.isNotEmpty()) "$auto (now: $now)" else auto))
                    spec.choices.forEach { (v, label) ->
                        add(v to (spec.choiceVerdicts[v]?.first?.takeIf { it.isNotEmpty() }?.let { "$label ($it)" } ?: label))
                    }
                    if (mine && chosen == null) add(text to text)
                }
                val idx = if (!mine) 0 else options.indexOfFirst { it.first == (chosen ?: text) }.coerceAtLeast(0)
                LabeledDropdown(spec.label, options.map { it.second }, idx) { i ->
                    val v = options[i].first
                    if (v == null) onReset() else onSet(v)
                }
                if (chosen != null) ChoiceExtras(spec, chosen, text) { to -> onSet(to) }
            }
            spec.type == "choice" -> {
                val idx = spec.choices.indexOfFirst { it.first == value?.toString() }.coerceAtLeast(0)
                LabeledDropdown(spec.label, spec.choices.map { it.second }, idx) { i -> onSet(spec.choices[i].first) }
            }
            else -> NumberOrTextField(spec, value, focus, onSet)
        }
        val (lead, rest) = spec.helpParts()
        var more by remember(spec.key) { mutableStateOf(false) }
        if (lead.isNotEmpty()) Hint(lead)
        val extra = listOfNotNull(
            rest.ifEmpty { null },
            spec.details.ifEmpty { null },
            spec.special.takeIf { it.isNotEmpty() }?.joinToString("; ") { "${it.first} = ${it.second}" },
        )
        if (extra.isNotEmpty()) {
            if (more) extra.forEach { Hint(it) }
            Text(
                if (more) "Less" else "More",
                fontSize = 12.sp,
                color = MaterialTheme.colorScheme.primary,
                modifier = Modifier.clickable { more = !more }.padding(vertical = 2.dp),
            )
        }
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            if (!readOnly) Chip(source.chip, if (source == ValueSource.DEFAULT) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.primary)
            if (showLevel && spec.level == "experimental") Chip("experimental", warnColor())
            if (showLevel && spec.level == "debug") Chip("debug", warnColor())
            if (spec.lossy) Chip("changes the reply", warnColor())
            if (spec.scope == "request") Chip("per message", MaterialTheme.colorScheme.onSurfaceVariant)
            if (spec.key in cfg.reloadKeys) Chip("needs reload", warnColor())
            Spacer(Modifier.weight(1f))
            if (!readOnly && mine) {
                val label = when {
                    planOffer -> "Use plan value" + (decision?.valueText?.ifEmpty { decision.value }?.let { ": $it" } ?: "")
                    source == ValueSource.YOU && decision != null && decision.group.ifEmpty { "set" } == "set" -> "Let the plan set it"
                    else -> "Reset"
                }
                TextButton(shape = Corner, onClick = onReset, contentPadding = PaddingValues(horizontal = 8.dp)) { Text(label, fontSize = 12.sp) }
            }
        }
    }
}

/**
 * A number (or `auto`, where the row accepts it) or free text, saved after a pause in the typing
 * ([AUTOSAVE_MS], the web UI's), by Done, or when the field is left. The text is the person's while
 * the field has the focus: a saved value comes back into it only once they leave, so a save made on
 * the way to "0.5" never takes the text from under their fingers. The bounds are the server's to
 * check: its refusal is what the screen says.
 */
@Composable
private fun NumberOrTextField(spec: ParamSpec, value: Any?, focus: FocusRequester, onSet: (Any?) -> Unit) {
    var text by remember(spec.key) { mutableStateOf(paramValueText(value)) }
    var focused by remember(spec.key) { mutableStateOf(false) }
    var error by remember(spec.key) { mutableStateOf<String?>(null) }
    // The value last sent, so a pause and the Done after it send it once.
    var sent by remember(spec.key) { mutableStateOf(paramValueText(value)) }
    LaunchedEffect(value) { if (!focused) { text = paramValueText(value); sent = text } }
    // [quiet]: a pause in the typing says nothing of a value that is not one yet ("0." or "").
    fun commit(quiet: Boolean = false) {
        if (text == sent) return
        val v = paramValueFromText(spec, text)
        if (v == null) {
            if (!quiet) error = if (spec.acceptsAuto) Words.t("settings.notA.auto", "type" to spec.type) else Words.t("settings.notA", "type" to spec.type)
            return
        }
        error = null
        sent = text
        onSet(v)
    }
    LaunchedEffect(text) {
        if (!focused || text == sent) return@LaunchedEffect
        delay(AUTOSAVE_MS)
        commit(quiet = true)
    }
    // Below the field: the problem, else what the value means (= off) and what is usual.
    val hint = error ?: listOfNotNull(spec.specialLabel(value)?.let { "= $it" }, spec.typicalText()).joinToString(", ").ifEmpty { null }
    OutlinedTextField(
        value = text,
        onValueChange = { text = it; error = null },
        label = { Text(spec.label) },
        suffix = spec.unit?.let { { Text(it, fontSize = 12.sp) } },
        isError = error != null,
        supportingText = hint?.let { { Text(it) } },
        singleLine = spec.type != "text",
        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Done),
        keyboardActions = KeyboardActions(onDone = { commit() }),
        modifier = Modifier.fillMaxWidth().focusRequester(focus).onFocusChanged { focused = it.isFocused; if (!it.isFocused) commit() },
    )
}

/** One choice of several that may hold together: a tick and its words, both tappable. */
@Composable
private fun TickRow(label: String, checked: Boolean, enabled: Boolean, onChange: (Boolean) -> Unit) {
    Row(
        Modifier.fillMaxWidth().clickable(enabled = enabled) { onChange(!checked) },
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Checkbox(checked = checked, onCheckedChange = onChange, enabled = enabled)
        Text(label, fontSize = 14.sp, color = MaterialTheme.colorScheme.onSurface.copy(alpha = if (enabled) 1f else 0.6f))
    }
}

/**
 * Beside one device choice: the plan's finding against it, in the server's words, and, for a card two
 * backends drive, which of them, once the choice is the person's ([current] is the value in force).
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun ChoiceExtras(spec: ParamSpec, choice: String, current: String?, onBackend: (String) -> Unit) {
    spec.choiceVerdicts[choice]?.let { (badge, why) ->
        if (badge.isNotEmpty()) Chip(badge, warnColor())
        if (why.isNotEmpty()) Hint(why)
    }
    val backends = spec.choiceBackends[choice].orEmpty()
    if (current != null && backends.size > 1) {
        SingleChoiceSegmentedButtonRow(Modifier.fillMaxWidth()) {
            backends.forEachIndexed { i, (v, label) ->
                SegmentedButton(
                    selected = v == current,
                    onClick = { onBackend(v) },
                    shape = SegmentedButtonDefaults.itemShape(i, backends.size),
                ) { Text(label) }
            }
        }
    }
}

/**
 * A palette's name, under the web's key `settings.theme.<id>`; an id the dictionary lacks reads as
 * itself, capitalised, rather than as its key.
 */
// words-family: settings.theme.
internal fun paletteName(id: String): String =
    Words.t("settings.theme.$id").takeIf { it != "settings.theme.$id" } ?: id.replaceFirstChar { it.uppercaseChar() }

/** The pause in typing after which a field saves itself: the web UI's. */
private const val AUTOSAVE_MS = 400L
