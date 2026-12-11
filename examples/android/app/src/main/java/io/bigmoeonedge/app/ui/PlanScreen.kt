package io.bigmoeonedge.app.ui

import androidx.compose.ui.text.font.FontWeight

import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.rotate
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.foundation.shape.CircleShape

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalClipboardManager
import androidx.compose.ui.platform.LocalUriHandler
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.engine.AppliedChange
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.engine.PlanFigures
import io.bigmoeonedge.app.engine.appliedChanges
import io.bigmoeonedge.app.engine.diagnosticText
import io.bigmoeonedge.app.engine.loadTargetChosen
import io.bigmoeonedge.app.engine.planFigures
import io.bigmoeonedge.app.engine.rateText
import io.bigmoeonedge.app.engine.PlanDecision
import io.bigmoeonedge.app.engine.PlanDevice
import io.bigmoeonedge.app.engine.PlanPool
import io.bigmoeonedge.app.engine.PlanProgress
import io.bigmoeonedge.app.engine.PlanPicture
import io.bigmoeonedge.app.engine.ConfigState
import io.bigmoeonedge.app.engine.ParamSpec
import io.bigmoeonedge.app.engine.PlanResult
import io.bigmoeonedge.app.engine.groupOfKey
import io.bigmoeonedge.app.engine.machineGroups
import io.bigmoeonedge.app.engine.MachineGroup
import io.bigmoeonedge.app.engine.partPicture
import androidx.compose.foundation.horizontalScroll
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.semantics.semantics
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Settings
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Image
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.TextUnit
import kotlinx.coroutines.launch
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.withStyle
import io.bigmoeonedge.app.data.formatBytes
import io.bigmoeonedge.app.text.Words
import io.bigmoeonedge.app.engine.planModelName
import java.util.Locale

/**
 * The plan: what the hardware planner measured on this phone and what it decided for the chosen
 * model, read top down as the web UI reads it (docs/screens.md): one sentence, Measure again and
 * Apply, the machine on the cutting mat (storage, memory, the devices in use, each on its picture's
 * plate, and the speed), the devices left out folded, the decisions grouped, the command. One
 * layout for every machine and the same one on every front-end: each block is a list of whatever
 * the plan holds. The plan itself lives in the engine state, which reads it again when a session
 * opens and when a turn ends, so this screen only draws it.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PlanScreen(
    modifier: Modifier = Modifier,
    onOpenSetting: (key: String) -> Unit = {},
    onOpenModels: () -> Unit = {},
    target: String = "",
    onLanded: () -> Unit = {},
) {
    val engine by Engine.state.collectAsStateWithLifecycle()
    val scope = rememberCoroutineScope()
    val snackbar = remember { SnackbarHostState() }
    var applied by remember { mutableStateOf<List<AppliedChange>?>(null) }

    // The engine reads the plan when it reaches the server, when a session opens and when a turn
    // ends: never a measurement, which on a phone takes a while and must not start on its own. A
    // screen opened before the engine got there asks once.
    LaunchedEffect(engine.serverUp) {
        if (engine.serverUp && engine.plan == null) Engine.refreshPlan()
    }
    fun measure() {
        applied = null
        Engine.measurePlan()
    }

    val cfg = engine.config
    val plan = engine.plan
    // A choice is changed where it is read, with the row Settings draws for it (from the parameter
    // table): no trip to Settings for one value.
    val editor = remember(engine.params, cfg) {
        val params = engine.params
        if (params == null || cfg == null) null
        else DecisionEditor(
            params, cfg,
            set = { k, v -> scope.launch { ConfigSaves.save(mapOf(k to v)).onFailure { snackbar.showSnackbar(failed(Words.t("settings.saveFailed"), it)) } } },
            reset = { k -> scope.launch { ConfigSaves.save(emptyMap(), listOf(k)).onFailure { snackbar.showSnackbar(failed(Words.t("settings.saveFailed"), it)) } } },
        )
    }
    val busy = engine.measuring
    // Apply waits out the load it starts: a second tap meanwhile would apply and load again.
    var applying by remember { mutableStateOf(false) }
    val planner = engine.info?.plannerAvailable ?: true
    // A plan is for the model a load opens: chosen on Models, which the table marks as a read-only group.
    val chosen = engine.info?.model != null || loadTargetChosen(engine.params, cfg)
    val canMeasure = planner && chosen && !busy && engine.serverUp
    val modelName = planModelName(plan, engine.params, cfg, engine.info?.model?.path)
    // One banner for whatever went wrong: the request, or a plan the server could not make.
    val shownError = engine.planError.ifEmpty { plan?.takeIf { it.available }?.error.orEmpty() }

    Scaffold(
        modifier = modifier,
        topBar = {
            TopAppBar(
                title = { Text(Words.t("nav.plan")) },
                actions = { SavingNote(Modifier.padding(end = 16.dp)) },
                navigationIcon = { Box(Modifier.padding(start = 16.dp)) { BrandMark(wordmark = false) } },
                colors = shellTopBarColors(),
            )
        },
        snackbarHost = { SnackbarHost(snackbar) },
    ) { padding ->
        Column(
            Modifier.padding(padding).fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(16.dp),
        ) {
            if (!planner) Text("This build does not include the hardware planner.", color = MaterialTheme.colorScheme.error)
            // Which model the plan is for, said first: a plan is for one model, and Measure is about it.
            if (modelName.isNotEmpty()) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(
                        buildAnnotatedString {
                            append("For ")
                            withStyle(SpanStyle(fontWeight = FontWeight.Bold)) { append(modelName) }
                        },
                        fontSize = 14.sp, modifier = Modifier.weight(1f),
                    )
                    TextButton(shape = Corner, onClick = onOpenModels) { Text("Change") }
                }
            } else if (!chosen && engine.params != null) {
                Text("Choose a model from Models: a plan is for one model on this phone.", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            // A failed plan can be retried where it says so: measuring is the person's tap, never automatic.
            if (shownError.isNotEmpty()) RetryLine(shownError, canMeasure) { measure() }
            if (busy || engine.planProgress != null) PlanProgressCard(engine.planProgress)
            // While a model loads, the plan the server holds is the previous session's: the new one
            // lands when the session opens. Said so, rather than shown as the loaded model's.
            val loading = engine.loading
            if (loading) {
                Text(
                    "Loading the model; the plan of this load shows once the session opens." +
                        if (plan?.available == true) " Below: the previous plan." else "",
                    fontSize = 13.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }

            val p = plan
            if (p?.available == true && cfg != null) {
                AutoPlanSwitch(cfg.autoPlan, planner) { on -> scope.launch { Engine.setAutoPlan(on) } }
            }
            when {
                p == null -> {}
                !p.available -> Text(p.error, color = MaterialTheme.colorScheme.error, fontSize = 13.sp)
                p.error.isNotEmpty() -> {} // in the banner above
                p.none -> Tile {
                    Text("Not measured yet.", fontSize = 22.sp, lineHeight = 26.sp)
                    Text(
                        if (modelName.isNotEmpty()) "Measure this phone for $modelName." else "Measure this phone to see what the plan does with the chosen model.",
                        fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    PrimaryAction(if (busy) "Measuring..." else "Measure", enabled = canMeasure) { measure() }
                }
                else -> PlanBody(
                    p,
                    canApply = !busy && !applying,
                    applying = applying,
                    onApply = {
                        val before = engine.config?.values.orEmpty()
                        applied = null
                        applying = true
                        scope.launch {
                            // Applying is using: the server loads the plan's model when it needs to.
                            Engine.applyPlan(load = true).onSuccess { c ->
                                applied = appliedChanges(before, c.values, engine.params.orEmpty())
                            }.onFailure { snackbar.showSnackbar(failed(Words.t("plan.applyFailed"), it)) }
                            applying = false
                        }
                    },
                    applied = applied,
                    canMeasure = canMeasure,
                    measuring = busy,
                    loading = loading,
                    onMeasure = { measure() },
                    reloadNeeded = engine.ready && cfg?.reloadRequired == true,
                    onOpenSetting = onOpenSetting,
                    editor = editor,
                    target = target,
                    onLanded = onLanded,
                    onCopied = { scope.launch { snackbar.showSnackbar(Words.t("plan.diagnostic.copied")) } },
                )
            }
            // With nothing loaded and no plan to show, the decisions the configuration carries from the
            // last applied plan, grouped the same way: the screen is never empty once a plan was made.
            val carried = cfg?.plan.orEmpty()
            if (engine.info?.model == null && carried.isNotEmpty() && (p == null || p.none || p.error.isNotEmpty() || !p.available)) {
                Text("Decisions from the last applied plan", style = MaterialTheme.typography.titleMedium)
                Hint("What the settings carry now; Measure shows the plan in full.")
                Decisions(carried, onOpenSetting, editor)
            }
            Spacer(Modifier.height(24.dp))
        }
    }
}

@Composable
private fun PrimaryAction(text: String, enabled: Boolean, onClick: () -> Unit) {
    Button(shape = Corner, colors = primaryButtonColors(), onClick = onClick, enabled = enabled, modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp)) {
        Text(text, fontSize = 16.sp)
    }
}

@Composable
private fun AutoPlanSwitch(checked: Boolean, enabled: Boolean, onChange: (Boolean) -> Unit) {
    Row(Modifier.fillMaxWidth().heightIn(min = 44.dp), verticalAlignment = Alignment.CenterVertically) {
        Text("Plan before every load", fontSize = 14.sp, modifier = Modifier.weight(1f))
        Switch(checked = checked, onCheckedChange = onChange, enabled = enabled)
    }
}

/** An error with the way to try again: Measure again, beside it. */
@Composable
private fun RetryLine(error: String, canMeasure: Boolean, onMeasure: () -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(error, color = MaterialTheme.colorScheme.error, fontSize = 13.sp, modifier = Modifier.weight(1f))
        OutlinedButton(shape = Corner, onClick = onMeasure, enabled = canMeasure) { Text("Measure again") }
    }
}

@Composable
private fun PlanBody(
    p: PlanResult,
    canApply: Boolean,
    applying: Boolean,
    onApply: () -> Unit,
    applied: List<AppliedChange>?,
    canMeasure: Boolean,
    measuring: Boolean,
    loading: Boolean,
    onMeasure: () -> Unit,
    reloadNeeded: Boolean,
    onOpenSetting: (String) -> Unit,
    editor: DecisionEditor?,
    target: String,
    onLanded: () -> Unit,
    onCopied: () -> Unit,
) {
    val clipboard = LocalClipboardManager.current
    if (p.warning.isNotEmpty()) Text(p.warning, fontSize = 13.sp, color = MaterialTheme.colorScheme.tertiary)
    val f = planFigures(p)
    // The verdict in a sentence, then the way to act on it; the speed is the mat's last part.
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        when {
            loading -> StatusBadge("From before this load", MaterialTheme.colorScheme.onSurfaceVariant)
            p.fromLastLoad -> StatusBadge("The loaded model runs this plan", okColor())
            p.cached -> StatusBadge("The last plan measured", MaterialTheme.colorScheme.onSurfaceVariant)
        }
        Text(p.sentence.ifEmpty { "Regime: ${p.regime}" }, style = MaterialTheme.typography.bodyLarge)
        if (p.machine.isNotEmpty()) Text(p.machine, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedButton(shape = Corner, onClick = onMeasure, enabled = canMeasure, modifier = Modifier.weight(1f).heightIn(min = 48.dp)) {
                Text(if (measuring) "Measuring..." else "Measure again")
            }
            Button(shape = Corner, colors = primaryButtonColors(), onClick = onApply, enabled = canApply, modifier = Modifier.weight(1f).heightIn(min = 48.dp)) {
                Text(if (applying) Words.t("plan.applying") else Words.t("plan.apply"))
            }
        }
        Text(Words.t("plan.apply.help"), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        applied?.let { changes ->
            if (changes.isEmpty()) {
                Text("Plan applied: every setting already had the plan's value.", fontSize = 13.sp, color = okColor())
            } else {
                Text("Plan applied. ${if (changes.size == 1) "One setting changed" else "${changes.size} settings changed"}:", fontSize = 13.sp, color = okColor())
                changes.forEach { c ->
                    Row(Modifier.fillMaxWidth().clickable { onOpenSetting(c.key) }.padding(vertical = 2.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        // Both sides share the row: a long value wraps in its own half instead of
                        // squeezing the label to a letter per line.
                        Text(c.label, fontSize = 13.sp, color = MaterialTheme.colorScheme.primary, modifier = Modifier.weight(1f))
                        Text("${c.from} → ${c.to}", style = FigureStyle, fontSize = 13.sp, textAlign = TextAlign.End,
                            modifier = Modifier.weight(1f, fill = false))
                    }
                }
            }
            if (reloadNeeded) Text("Some applied values need a model reload: Settings has the Reload.", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }

    // The machine as the model moves through it, top to bottom, on the mat: storage, memory, the
    // devices that compute, the speed. The devices the run leaves out fold below it.
    MachineMat(p, f)
    OtherDevices(p.devices.filter { it.status != "used" })
    WhyThisPlan(p)

    HitsLine(f)
    if (p.notApplicable.isNotEmpty()) {
        Text("Decided, but not a setting this app can hold: ${p.notApplicable.joinToString("; ")}", fontSize = 12.sp, color = MaterialTheme.colorScheme.tertiary)
    }

    Text(Words.t("machine.tab.choices"), style = MaterialTheme.typography.titleMedium)
    Hint(Words.t("machine.choices.hint"))
    val groups = remember(p.decisions, editor) {
        editor?.let { e -> machineGroups(p.decisions, e.params, e.cfg.userKeys) }.orEmpty()
    }
    if (editor != null) MachineWalk(p, groups, editor, target, onLanded, onOpenSetting)
    // What the walk does not hold: a decision outside the machine's groups, and the notes.
    val walked = remember(groups) { groups.flatMap { g -> g.decisions.map { it.knob } }.toSet() }
    Decisions(p.decisions.filter { it.knob !in walked }, onOpenSetting, editor)

    Folded(Words.t("machine.tab.runs")) { RecentRuns() }

    // The one place a run is copied as a command, on every UI: folded, with the diagnostic beside it.
    Text(Words.t("machine.dev"), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    if (p.args.isNotEmpty()) Folded(Words.t("plan.section.command")) {
        SelectionContainer { Text("bmoe-cli " + p.args.joinToString(" "), fontFamily = MonoFont, fontSize = 11.sp) }
        OutlinedButton(shape = Corner, onClick = { clipboard.setText(AnnotatedString("bmoe-cli " + p.args.joinToString(" "))); onCopied() }) { Text(Words.t("action.copy")) }
    }
    // The planner's whole account is not shown (every line of it has a worded twin above); it goes on
    // the clipboard with the command, for a bug report.
    val uri = LocalUriHandler.current
    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        OutlinedButton(shape = Corner, onClick = { clipboard.setText(AnnotatedString(diagnosticText(p.args, p.explain))); onCopied() }, modifier = Modifier.weight(1f)) {
            Text(Words.t("plan.diagnostic"))
        }
        TextButton(shape = Corner, onClick = { runCatching { uri.openUri(PLANNING_DOC) } }, modifier = Modifier.weight(1f)) { Text(Words.t("plan.howItDecides")) }
    }
    Text(Words.t("plan.diagnostic.help"), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
}

private const val PLANNING_DOC = "https://github.com/Helldez/BigMoeOnEdge/blob/main/docs/hardware-planning.md"

/** The machine's three roles keep one colour each on every screen (docs/design.md): series 1 to 3. */
private enum class Role { STORAGE, MEMORY, COMPUTE }

@Composable
private fun roleColour(r: Role): Color = tokens.series[r.ordinal]

/** A part's picture plate on the mat: its width, and where the connectors run (down its middle). */
private val PlateWidth = 96.dp
private val PlateHeight = 64.dp
private val MatCorner = RoundedCornerShape(6.dp)
private val PlateCorner = RoundedCornerShape(3.dp)

/**
 * The cutting mat the machine's parts lie on, as the web UI draws it (ui/src/app.css, `.mat`): a
 * hairline every 16 dp, a firmer one every 80 dp, ruler ticks along the top and the left, all in
 * the line colour, so the mat holds in every palette.
 */
private fun Modifier.matGrid(line: Color): Modifier = drawBehind {
    val minor = 16.dp.toPx()
    val major = 80.dp.toPx()
    val fine = line.copy(alpha = line.alpha * 0.55f)
    val hair = 0.5.dp.toPx()
    val firm = 1.dp.toPx()
    var x = 0f
    while (x <= size.width) {
        val onMajor = (x / major).let { kotlin.math.abs(it - kotlin.math.round(it)) < 0.01f }
        drawLine(if (onMajor) line else fine, Offset(x, 0f), Offset(x, size.height), if (onMajor) firm else hair)
        drawLine(line, Offset(x, 0f), Offset(x, (if (onMajor) 10.dp else 5.dp).toPx()), firm)
        x += minor
    }
    var y = 0f
    while (y <= size.height) {
        val onMajor = (y / major).let { kotlin.math.abs(it - kotlin.math.round(it)) < 0.01f }
        drawLine(if (onMajor) line else fine, Offset(0f, y), Offset(size.width, y), if (onMajor) firm else hair)
        drawLine(line, Offset(0f, y), Offset((if (onMajor) 10.dp else 5.dp).toPx(), y), firm)
        y += minor
    }
}

/** Storage, then memory, then every device the run uses, then the speed, joined by connectors in the colour of the part they leave. */
@Composable
private fun MachineMat(p: PlanResult, f: PlanFigures) {
    Column(
        Modifier.fillMaxWidth().clip(MatCorner).background(tokens.bg).matGrid(tokens.line)
            .border(1.dp, tokens.lineStrong, MatCorner).padding(start = 14.dp, end = 14.dp, top = 16.dp, bottom = 12.dp),
    ) {
        MatPart(
            Role.STORAGE, p.host?.storagePicture, "Storage",
            figure = f.storageGbs?.let { String.format(Locale.US, "%.1f", it) }, unit = "GB/s",
            sub = if (p.modelFileBytes > 0) "Holds the model, ${formatBytes(p.modelFileBytes)}" else "Holds the model",
            out = Role.STORAGE,
        )
        MatConnector(
            Role.STORAGE,
            if (p.declined) "The model is read from here once, as it loads."
            else "The parts of the model not in memory are read from here while it writes.",
        )
        val host = p.pools.firstOrNull { it.name == "host" } ?: p.pools.firstOrNull()
        val used = p.devices.filter { it.status == "used" }
        var memoryOpen by remember { mutableStateOf(false) }
        val held = f.heldBytes?.let { formatBytes(it) }
        MatPart(
            Role.MEMORY, p.host?.memoryPicture,
            host?.let { if (it.capBytes > 0) "Memory, ${formatBytes(it.capBytes)}" else it.label } ?: "Memory",
            figure = held?.substringBefore(' '), unit = held?.let { "${it.substringAfter(' ')} held" }.orEmpty(),
            sub = host?.takeIf { it.estimated }?.let { "An even share of the devices' sum" }.orEmpty(),
            open = if (p.pools.isNotEmpty()) memoryOpen else null,
            onClick = { memoryOpen = !memoryOpen },
            // Opened, the memory's rows sit between this part and the next line, as the words say no
            // device is used: the line starts below them.
            out = if ((memoryOpen && p.pools.isNotEmpty()) ||
                (used.isEmpty() && p.devicesNoneText.isNotEmpty())) null else Role.MEMORY,
        ) {
            if (host != null) MemoryBar(host)
        }
        // What the memory holds, row by row, on a tap: closed, the bar says enough.
        if (memoryOpen && p.pools.isNotEmpty()) {
            Column(
                Modifier.padding(top = 8.dp).fillMaxWidth().clip(PlateCorner).background(tokens.surface.copy(alpha = 0.92f)).padding(horizontal = 10.dp, vertical = 8.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                if (host != null) MemoryRows(host)
                p.pools.filter { it !== host }.forEach { pool ->
                    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        Row(Modifier.fillMaxWidth()) {
                            Text(pool.label + if (pool.estimated) " (an even share of the devices' sum)" else "", fontSize = 14.sp, modifier = Modifier.weight(1f))
                            if (pool.capBytes > 0) Text("of " + formatBytes(pool.capBytes), fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                        MemoryBar(pool)
                        MemoryRows(pool)
                    }
                }
            }
        }
        if (used.isNotEmpty()) {
            MatConnector(Role.MEMORY, p.lanes.joinToString(", ") { "${it.label} on ${it.on.joinToString(" and ")}" })
            used.forEachIndexed { i, d ->
                if (i > 0) MatConnector(Role.MEMORY, "")
                MatPart(
                    Role.COMPUTE, d.picture, d.description.ifEmpty { d.name },
                    note = d.name.takeIf { d.description.isNotEmpty() && it != d.description }.orEmpty(),
                    out = if (i < used.lastIndex) Role.MEMORY else Role.COMPUTE,
                ) {
                    if (d.badge.isNotEmpty()) JobBadge(d.badge)
                    if (d.rateText.isNotEmpty()) MatText(d.rateText, MaterialTheme.colorScheme.onSurface)
                    if (d.why.isNotEmpty()) MatText(d.why)
                }
            }
            MatConnector(Role.COMPUTE, "")
        } else {
            if (p.devicesNoneText.isNotEmpty()) MatText(p.devicesNoneText, modifier = Modifier.padding(top = 8.dp))
            MatConnector(Role.MEMORY, "")
        }
        MatSpeed(f, p.fromLastLoad)
    }
}

/** Words on the mat: on a wash of the ground, so the grid does not run through them. */
@Composable
private fun MatText(text: String, colour: Color = MaterialTheme.colorScheme.onSurfaceVariant, size: Int = 12, modifier: Modifier = Modifier) {
    Text(text, fontSize = size.sp, lineHeight = (size + 4).sp, color = colour, modifier = modifier.background(tokens.bg.copy(alpha = 0.8f)).padding(horizontal = 2.dp))
}

/** A part's picture on its plate: the drawing in the text's ink, or an empty plate for a picture this app does not carry. */
@Composable
private fun Plate(picture: PlanPicture?, width: Dp, height: Dp, faded: Boolean = false) {
    Box(
        Modifier.size(width, height).clip(PlateCorner).background(tokens.surface).border(1.dp, tokens.lineStrong, PlateCorner),
        contentAlignment = Alignment.Center,
    ) {
        val drawing = picture?.let { DevicePictures[it.name] }
        if (drawing != null) {
            Image(
                painterResource(drawing), contentDescription = picture.alt.ifEmpty { null },
                colorFilter = ColorFilter.tint(tokens.text), contentScale = ContentScale.Fit,
                modifier = Modifier.fillMaxSize(0.88f).alpha(if (faded) 0.6f else 1f),
            )
        }
    }
}

/** A role's key: its colour with an edge, so a light one still holds its square on the paper. */
@Composable
private fun RoleKey(role: Role) {
    Box(Modifier.size(10.dp).clip(RoundedCornerShape(1.dp)).background(roleColour(role)).border(1.dp, tokens.shadow.copy(alpha = 0.3f), RoundedCornerShape(1.dp)))
}

/**
 * One part of the machine on the mat: its picture on a plate, then its role's key and name, the one
 * figure it is known by set large with its unit small, a line, and what it holds. With [open] it
 * opens on a tap (a chevron says so).
 */
@Composable
private fun MatPart(
    role: Role,
    picture: PlanPicture?,
    title: String,
    note: String = "",
    figure: String? = null,
    unit: String = "",
    sub: String = "",
    open: Boolean? = null,
    onClick: () -> Unit = {},
    out: Role? = null,
    content: @Composable ColumnScope.() -> Unit = {},
) {
    val tap = if (open != null) Modifier.clickable(onClick = onClick) else Modifier
    // As tall as its words: the plate sits at the top, and the line it leaves by ([out]) runs from
    // the plate's foot down the rest of the row, so it meets the connector below with no gap.
    Row(Modifier.fillMaxWidth().height(IntrinsicSize.Min).then(tap), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        Column(Modifier.width(PlateWidth).fillMaxHeight(), horizontalAlignment = Alignment.CenterHorizontally) {
            Plate(picture, PlateWidth, PlateHeight)
            if (out != null) ConnectorBar(out, Modifier.weight(1f))
        }
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                RoleKey(role)
                Text(
                    buildAnnotatedString {
                        withStyle(SpanStyle(fontWeight = FontWeight.Bold)) { append(title) }
                        if (note.isNotEmpty()) withStyle(SpanStyle(color = tokens.muted, fontWeight = FontWeight.Normal, fontSize = 13.sp)) { append("  $note") }
                    },
                    fontSize = 15.sp, modifier = Modifier.weight(1f, fill = false).background(tokens.bg.copy(alpha = 0.8f)).padding(horizontal = 2.dp),
                )
                if (open != null) Chevron(open)
            }
            if (figure != null) {
                Row(Modifier.background(tokens.bg.copy(alpha = 0.8f)).padding(horizontal = 2.dp), verticalAlignment = Alignment.Bottom) {
                    Text(figure, fontFamily = DisplayFont, fontWeight = FontWeight.ExtraBold, fontSize = 26.sp, lineHeight = 28.sp, modifier = Modifier.alignByBaseline())
                    if (unit.isNotEmpty()) Text(" $unit", fontSize = 13.sp, color = tokens.muted, modifier = Modifier.alignByBaseline())
                }
            }
            if (sub.isNotEmpty()) MatText(sub)
            content()
        }
    }
}

/** The line from one part down to the next, under the plates' middle, in the colour of the part it leaves, with what moves along it. */
@Composable
private fun MatConnector(from: Role, caption: String) {
    Row(Modifier.fillMaxWidth().heightIn(min = 30.dp).height(IntrinsicSize.Min), verticalAlignment = Alignment.CenterVertically) {
        Box(Modifier.width(PlateWidth).fillMaxHeight(), contentAlignment = Alignment.Center) {
            ConnectorBar(from, Modifier.fillMaxHeight())
        }
        if (caption.isNotEmpty()) {
            Text(
                caption, fontSize = 12.sp, lineHeight = 16.sp, fontWeight = FontWeight.SemiBold,
                modifier = Modifier.padding(start = 12.dp, top = 6.dp, bottom = 6.dp).background(tokens.bg.copy(alpha = 0.8f)).padding(horizontal = 2.dp),
            )
        }
    }
}

/** The line itself, square at both ends: a part's rail and the connector below it read as one line. */
@Composable
private fun ConnectorBar(role: Role, modifier: Modifier) {
    Box(modifier.width(4.dp).background(roleColour(role)))
}

/** A job the device does in this run: the compute key and its words in ink, not a state's colour (the web UI's `job` badge). */
@Composable
private fun JobBadge(text: String) {
    Row(
        Modifier.clip(RoundedCornerShape(4.dp)).background(tokens.surface2).padding(horizontal = 7.dp, vertical = 2.dp),
        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(5.dp),
    ) {
        Box(Modifier.size(8.dp).clip(RoundedCornerShape(1.dp)).background(roleColour(Role.COMPUTE)))
        Text(text, fontSize = 12.sp, color = tokens.text)
    }
}

/** The figure the screen is about, at the mat's foot: tokens a second, measured once the model answered, else expected. */
@Composable
private fun MatSpeed(f: PlanFigures, fromLastLoad: Boolean) {
    val rate = f.measuredTokS ?: f.predictedTokS
    if (rate == null) {
        MatText("No speed yet: it shows here once the model answers.", size = 13)
        return
    }
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Row(verticalAlignment = Alignment.Bottom, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Readout(rateText(rate), 60.sp)
            MatText(
                if (f.measuredTokS != null) "tokens a second\non the last answer" else "tokens a second,\nexpected",
                size = 13, modifier = Modifier.padding(bottom = 4.dp),
            )
        }
        when {
            f.measuredTokS != null && f.speedCheck != null -> Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                StatusBadge(f.speedCheck.badge, if (f.speedCheck.ok) okColor() else warnColor())
                MatText(f.speedCheck.against, size = 13)
            }
            f.measuredTokS != null && f.predictedTokS != null ->
                MatText("${rateText(f.predictedTokS)} tokens a second expected under this plan", size = 13)
            else -> MatText(if (fromLastLoad) "Measured after the first answer" else "Measured after a load", size = 13)
        }
    }
}

/**
 * The one measured figure in the dot-matrix face (docs/design.md, "Type"). The face draws a point as
 * a five-dot cross that reads as a plus, so the point is one cell of the matrix on the digits' bottom
 * row, as the web UI's Readout draws it.
 */
@Composable
private fun Readout(value: String, size: TextUnit) {
    val style = TextStyle(fontFamily = ReadoutFont, fontWeight = FontWeight(800), fontSize = size, lineHeight = size * 0.9f, fontFeatureSettings = "tnum", color = tokens.text)
    val cell = with(LocalDensity.current) { (size * 0.085f).toDp() }
    val gap = with(LocalDensity.current) { (size * 0.06f).toDp() }
    Row(Modifier.clearAndSetSemantics { contentDescription = value }) {
        value.split('.').forEachIndexed { i, part ->
            if (i > 0) Box(Modifier.alignBy { it.measuredHeight }.padding(horizontal = gap).size(cell).background(tokens.text))
            Text(part, style = style, maxLines = 1, modifier = Modifier.alignByBaseline())
        }
    }
}

/** The devices the run leaves out, folded under the mat: each its plate, faded, its words and its badge; why on a tap. */
@Composable
private fun OtherDevices(devices: List<PlanDevice>) {
    if (devices.isEmpty()) return
    var open by remember { mutableStateOf(false) }
    Surface(color = tokens.surface, shape = MatCorner, border = BorderStroke(1.dp, tokens.lineStrong), modifier = Modifier.fillMaxWidth()) {
        Column {
            Row(Modifier.fillMaxWidth().clickable { open = !open }.heightIn(min = 48.dp).padding(horizontal = 14.dp), verticalAlignment = Alignment.CenterVertically) {
                Text("Other devices", fontSize = 15.sp, fontWeight = FontWeight.Bold, modifier = Modifier.weight(1f))
                Text("${devices.size} not used", fontSize = 13.sp, color = tokens.muted)
                Spacer(Modifier.width(4.dp))
                Chevron(open)
            }
            if (open) devices.forEach { d ->
                HorizontalDivider(color = tokens.line)
                OtherDeviceRow(d)
            }
        }
    }
}

@Composable
private fun OtherDeviceRow(d: PlanDevice) {
    var why by remember { mutableStateOf(false) }
    Column(Modifier.fillMaxWidth().clickable(enabled = d.why.isNotEmpty()) { why = !why }.padding(horizontal = 14.dp, vertical = 8.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Box(Modifier.alpha(0.75f)) { Plate(d.picture, 56.dp, 38.dp, faded = true) }
            Column(Modifier.weight(1f)) {
                Text(d.name, fontSize = 14.sp, fontWeight = FontWeight.Bold)
                val line = listOf(d.description.takeIf { it != d.name }.orEmpty(), d.rateText).filter { it.isNotEmpty() }.joinToString(", ")
                if (line.isNotEmpty()) Text(line, fontSize = 12.sp, color = tokens.muted)
            }
            if (d.badge.isNotEmpty()) StatusBadge(d.badge, deviceColour(d))
        }
        if (why) Text(d.why, fontSize = 12.sp, color = tokens.muted)
    }
}

/** The cache hit rate: measured with a mark at the credited one, or the credited one alone. */
@Composable
private fun HitsLine(f: PlanFigures) {
    val measured = f.measuredHitPct
    val credited = f.creditedHitPct
    if (measured == null && credited == null) return
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("Cache hits", style = MaterialTheme.typography.titleSmall, modifier = Modifier.weight(1f))
            Text(
                String.format(Locale.US, "%.0f%%", measured ?: credited) + if (measured != null) " measured" else " credited",
                style = FigureStyle,
            )
        }
        Meter(((measured ?: credited ?: 0.0) / 100).toFloat(), roleColour(Role.MEMORY), mark = if (measured != null) credited?.let { (it / 100).toFloat() } else null)
        if (measured != null && credited != null) {
            Text(String.format(Locale.US, "The mark is the %.0f%% credited", credited), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

/**
 * One pool as one bar: every held row a run in memory's colour, parted by a gap, then what is free,
 * against the larger of the cap and the sum. The parts are told apart by their gaps and their rows
 * (on a tap), not by hue: memory keeps one colour.
 */
@Composable
private fun MemoryBar(pool: PlanPool) {
    val held = pool.rows.filter { !it.inTurn }
    val sum = held.sumOf { it.bytes }
    val whole = maxOf(pool.capBytes, sum).coerceAtLeast(1)
    val free = whole - sum
    val memory = roleColour(Role.MEMORY)
    Row(Modifier.fillMaxWidth().padding(top = 4.dp).height(10.dp), horizontalArrangement = Arrangement.spacedBy(2.dp)) {
        held.forEach { r ->
            val w = r.bytes.toFloat() / whole
            if (w > 0f) Box(Modifier.fillMaxHeight().weight(w).clip(RoundedCornerShape(1.dp)).background(memory))
        }
        if (free > 0) Box(Modifier.fillMaxHeight().weight(free.toFloat() / whole).clip(RoundedCornerShape(1.dp)).background(tokens.surface2))
    }
}

/** A pool's rows: what each holds, locked or not, what stays free, and what a prompt borrows. */
@Composable
private fun MemoryRows(pool: PlanPool) {
    val held = pool.rows.filter { !it.inTurn }
    val free = maxOf(pool.capBytes, held.sumOf { it.bytes }) - held.sumOf { it.bytes }
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        held.forEachIndexed { i, r ->
            if (i > 0) HorizontalDivider(color = tokens.line)
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(r.label, fontSize = 13.sp)
                if (r.locked) StatusBadge("locked", MaterialTheme.colorScheme.onSurfaceVariant)
                Spacer(Modifier.weight(1f))
                Text(formatBytes(r.bytes), fontFamily = MonoFont, fontSize = 13.sp)
            }
        }
        if (free > 0) {
            if (held.isNotEmpty()) HorizontalDivider(color = tokens.line)
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Free", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.weight(1f))
                Text(formatBytes(free), fontFamily = MonoFont, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        pool.rows.filter { it.inTurn }.forEach {
            Text("${it.label}: ${formatBytes(it.bytes)} borrowed from the expert cache while a prompt runs, given back after.", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

/** The three groups: the settings the plan decided, open; the ones it left and the notes, folded. */
/** What a choice needs to be changed in place: the table's rows, the configuration, and the two writes. */
private class DecisionEditor(
    val params: List<ParamSpec>,
    val cfg: ConfigState,
    val set: (key: String, value: Any?) -> Unit,
    val reset: (key: String) -> Unit,
)

/**
 * Why the plan is what it is, in the order the planner reasons (the web UI's "Why this plan"): the
 * memory free, the model against it, and what follows. Each line is the server's own words; the
 * speed that comes of it is the mat's last part, just above.
 */
@Composable
private fun WhyThisPlan(p: PlanResult) {
    val host = p.host
    val regime = p.decisions.firstOrNull { it.knob == "regime" }
    Tile {
        GroupTitle(Words.t("machine.why"), null)
        if (host != null && host.memoryTotal > 0) {
            WhyStep(Words.t("machine.story.memory"), "${formatBytes(host.holdable)} of ${formatBytes(host.memoryTotal)}", host.text)
        }
        if (p.modelFileBytes > 0) WhyStep(Words.t("machine.story.model"), formatBytes(p.modelFileBytes), p.modelSizeText)
        WhyStep(Words.t("machine.story.so"), p.sentence.ifEmpty { p.regime }, regime?.brief.orEmpty(), last = true)
    }
}

@Composable
private fun WhyStep(title: String, figure: String, text: String, last: Boolean = false) {
    Column(Modifier.fillMaxWidth().padding(vertical = 4.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
        Text(title, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        Text(figure, style = if (last) MaterialTheme.typography.bodyLarge else FigureStyle, fontWeight = FontWeight.SemiBold)
        if (text.isNotEmpty()) Text(text, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
    if (!last) Text("↓", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
}

@Composable
private fun Decisions(all: List<PlanDecision>, onOpenSetting: (String) -> Unit, editor: DecisionEditor?) {
    val by = all.groupBy { it.group.ifEmpty { "set" } }
    by["set"]?.let { rows ->
        Tile {
            GroupTitle("Set by the plan", rows.size)
            rows.forEachIndexed { i, d ->
                if (i > 0) HorizontalDivider(color = tokens.line)
                DecisionRow(d, onOpenSetting, editor)
            }
        }
    }
    by["kept"]?.let { rows ->
        Folded("Left as is", "Settings the plan looked at and left as they were.", count = rows.size) { rows.forEach { DecisionRow(it, onOpenSetting, editor) } }
    }
    by["notes"]?.let { rows ->
        Folded("Notes", "What the plan measured and weighed. None of these is a setting.", count = rows.size) { rows.forEach { DecisionRow(it, onOpenSetting, null) } }
    }
}

@Composable
private fun GroupTitle(title: String, count: Int?) {
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(title, style = MaterialTheme.typography.titleSmall)
        if (count != null) Text("$count", style = FigureStyle, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

/** A disclosure's chevron: down when closed, turned up when open. */
@Composable
private fun Chevron(open: Boolean) {
    val turn by androidx.compose.animation.core.animateFloatAsState(if (open) 180f else 0f, label = "chevron")
    Icon(
        androidx.compose.material.icons.Icons.Filled.KeyboardArrowDown, contentDescription = if (open) "Close" else "Open",
        tint = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.size(20.dp).rotate(turn),
    )
}

/** One choice: its label, where its value came from, the value; on a tap the brief, the full reason behind Why, and the setting. */
@Composable
private fun DecisionRow(d: PlanDecision, onOpenSetting: (String) -> Unit, editor: DecisionEditor?, landing: Boolean = false) {
    var open by remember(landing) { mutableStateOf(landing) }
    var why by remember { mutableStateOf(false) }
    // What Keep this or Back to automatic did, said under the row until it is closed.
    var said by remember(d.knob) { mutableStateOf("") }
    Column(Modifier.fillMaxWidth().clickable { open = !open }.padding(vertical = 8.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Column(Modifier.weight(1f)) {
                Text(d.label.ifEmpty { d.knob }, fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
                SourceLabel(d.source)
            }
            val shown = d.valueText.ifEmpty { d.value.takeIf { it != "-" }.orEmpty() }
            if (shown.isNotEmpty()) Text(shown, style = FigureStyle, fontWeight = FontWeight.SemiBold, textAlign = TextAlign.End, modifier = Modifier.widthIn(max = 160.dp))
            Chevron(open)
        }
        if (open) {
            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                Text(d.brief.ifEmpty { d.reason }, fontSize = 13.sp)
                if (d.brief.isNotEmpty() && d.brief != d.reason) {
                    Row(Modifier.clickable { why = !why }, verticalAlignment = Alignment.CenterVertically) {
                        Text("Why", fontSize = 13.sp, color = MaterialTheme.colorScheme.primary)
                        Chevron(why)
                    }
                    if (why) Text(d.reason, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                // A choice is changed where it is read: a value tried against the plan first, then kept.
                // A knob the table has no editable row for still links to Settings.
                val spec = editor?.params?.firstOrNull { it.key == d.knob && it.type != "path" && !it.groupReadOnly }
                if (spec != null && d.group != "notes") {
                    TryDecision(spec, d, yours = spec.key in editor.cfg.userKeys) { said = it }
                    if (said.isNotEmpty()) Text(said, fontSize = 12.sp, color = okColor())
                } else if (d.label.isNotEmpty() && d.group != "notes") {
                    Text("${d.label} in Settings", fontSize = 13.sp, color = MaterialTheme.colorScheme.primary, modifier = Modifier.clickable { onOpenSetting(d.knob) })
                }
            }
        }
    }
}

/**
 * How this phone runs the model, as a walk through its parts (the web UI's Choices): one step per
 * group the table places on the machine, each with its part's picture. A step shows the plan's
 * decisions in it first, each changed where it is read as before, then the group's other settings,
 * the deeper ones folded, and Back and Next naming the step on either side. A link to one of its
 * settings ([target]) opens its step and lands on the row.
 */
@Composable
private fun MachineWalk(
    p: PlanResult,
    groups: List<MachineGroup>,
    ed: DecisionEditor,
    target: String,
    onLanded: () -> Unit,
    onOpenSetting: (String) -> Unit,
) {
    if (groups.isEmpty()) return
    var at by rememberSaveable { mutableStateOf(0) }
    var landedOn by remember { mutableStateOf("") }
    LaunchedEffect(target, groups) {
        if (target.isEmpty()) return@LaunchedEffect
        val i = groupOfKey(groups, target)
        onLanded()
        if (i >= 0) {
            at = i
            landedOn = target
        }
    }
    val step = at.coerceIn(0, groups.size - 1)
    val g = groups[step]
    val decided = remember(ed.cfg.plan) { ed.cfg.plan.orEmpty().associateBy { it.knob } }
    // One setting of the step, drawn as the Settings screen draws it.
    val field: @Composable (ParamSpec, Boolean) -> Unit = { spec, showLevel ->
        ParamRow(
            spec, ed.cfg, decided[spec.key], readOnly = false, landing = spec.key == landedOn,
            onSet = { ed.set(spec.key, it) }, onReset = { ed.reset(spec.key) }, showLevel = showLevel,
        )
    }

    Row(
        Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).semantics { contentDescription = Words.t("machine.path") },
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        groups.forEachIndexed { i, s ->
            val on = i == step
            Surface(
                shape = Corner,
                color = if (on) tokens.surface2 else tokens.surface,
                border = BorderStroke(1.dp, if (on) tokens.accent else tokens.line),
                modifier = Modifier.clickable { at = i },
            ) {
                Row(
                    Modifier.heightIn(min = 44.dp).padding(horizontal = 8.dp, vertical = 4.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    PartPlate(partPicture(p, s.part), 32.dp)
                    Text("${i + 1}", style = FigureStyle, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    Text(s.label, fontSize = 14.sp, fontWeight = if (on) FontWeight.SemiBold else FontWeight.Medium, maxLines = 1)
                    if (s.yours > 0) Text(Words.t("machine.step.yours", "n" to s.yours), fontSize = 11.sp, color = tokens.accent, maxLines = 1)
                }
            }
        }
    }
    Tile {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            PartPlate(partPicture(p, g.part), 56.dp)
            Column(Modifier.weight(1f)) {
                Text(Words.t("machine.step.of", "n" to step + 1, "total" to groups.size), style = FigureStyle, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                Text(g.label, style = MaterialTheme.typography.titleMedium)
                if (g.help.isNotEmpty()) Text(g.help, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        if (g.decisions.isNotEmpty()) {
            GroupTitle(Words.t("machine.step.decided"), null)
            g.decisions.forEachIndexed { i, d ->
                if (i > 0) HorizontalDivider(color = tokens.line)
                key(d.knob) { DecisionRow(d, onOpenSetting, ed, landing = d.knob == landedOn) }
            }
        }
        if (g.rows.isNotEmpty()) {
            GroupTitle(Words.t("machine.step.settings"), null)
            g.rows.forEach { field(it, false) }
        }
        if (g.more.isNotEmpty()) {
            var open by remember(g.group, landedOn) { mutableStateOf(g.more.any { it.key == landedOn }) }
            Row(Modifier.fillMaxWidth().clickable { open = !open }.heightIn(min = 44.dp), verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.weight(1f)) { GroupTitle(Words.t("machine.step.more", "n" to g.more.size), null) }
                Chevron(open)
            }
            if (open) g.more.forEach { field(it, true) }
        }
        Row(Modifier.fillMaxWidth().padding(top = 8.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            if (step > 0) {
                OutlinedButton(shape = Corner, onClick = { at = step - 1 }, modifier = Modifier.weight(1f).heightIn(min = 48.dp)) {
                    Text(Words.t("machine.step.back", "label" to groups[step - 1].label), maxLines = 2, textAlign = TextAlign.Center)
                }
            } else {
                Spacer(Modifier.weight(1f))
            }
            if (step < groups.size - 1) {
                Button(shape = Corner, colors = primaryButtonColors(), onClick = { at = step + 1 }, modifier = Modifier.weight(1f).heightIn(min = 48.dp)) {
                    Text(Words.t("machine.step.next", "label" to groups[step + 1].label), maxLines = 2, textAlign = TextAlign.Center)
                }
            } else {
                Spacer(Modifier.weight(1f))
            }
        }
    }
}

/** A part's picture on a small plate, or a gear for a step about no one part (diagnostics). */
@Composable
internal fun PartPlate(picture: PlanPicture?, size: Dp) {
    if (picture != null && DevicePictures[picture.name] != null) {
        Plate(picture, size, size)
    } else {
        Box(
            Modifier.size(size).clip(PlateCorner).background(tokens.surface).border(1.dp, tokens.lineStrong, PlateCorner),
            contentAlignment = Alignment.Center,
        ) {
            Icon(
                Icons.Filled.Settings, contentDescription = null,
                tint = tokens.text, modifier = Modifier.size(size * 0.6f),
            )
        }
    }
}

/** A measurement in progress, in the server's words: done, running, how many to go. Models shows it during a load too. */
@Composable
fun PlanProgressCard(p: PlanProgress?) {
    var done by remember { mutableStateOf(listOf<String>()) }
    var last by remember { mutableStateOf("") }
    LaunchedEffect(p) {
        if (p == null) return@LaunchedEffect
        if (p.index == 0) done = emptyList()
        if (last.isNotEmpty() && last != p.label && last !in done) done = done + last
        last = p.label
    }
    Tile {
        Text("Measuring this phone", fontSize = 18.sp)
        Meter(if (p != null && p.count > 0) p.index.toFloat() / p.count else 0f, MaterialTheme.colorScheme.primary)
        done.forEach { StepLine("done", okColor(), it) }
        if (p != null) {
            StepLine("running", MaterialTheme.colorScheme.primary, p.label)
            val left = p.count - p.index - 1
            if (left > 0) StepLine("next", MaterialTheme.colorScheme.onSurfaceVariant, "$left more")
        }
    }
}

@Composable
private fun StepLine(state: String, colour: Color, label: String) {
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        Box(Modifier.widthIn(min = 72.dp)) { StatusBadge(state, colour) }
        Text(label, fontSize = 14.sp)
    }
}

// ── small pieces: the card, the well, the meter, the badge (docs/design.md) ──

@Composable
private fun Tile(content: @Composable ColumnScope.() -> Unit) {
    BmoeCard(content = content)
}

@Composable
private fun Folded(title: String, hint: String = "", count: Int? = null, content: @Composable ColumnScope.() -> Unit) {
    var open by remember { mutableStateOf(false) }
    Tile {
        Row(Modifier.fillMaxWidth().clickable { open = !open }.heightIn(min = 32.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.weight(1f)) { GroupTitle(title, count) }
            Chevron(open)
        }
        if (hint.isNotEmpty()) Text(hint, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        if (open) content()
    }
}

@Composable
private fun Meter(fraction: Float, colour: Color, mark: Float? = null) {
    Box(Modifier.fillMaxWidth().height(8.dp).clip(CircleShape).background(MaterialTheme.colorScheme.surfaceContainerHigh)) {
        Box(Modifier.fillMaxHeight().fillMaxWidth(fraction.coerceIn(0f, 1f)).background(colour))
        mark?.let { m ->
            Row(Modifier.fillMaxSize()) {
                if (m > 0f) Spacer(Modifier.fillMaxHeight().weight(m.coerceIn(0.001f, 1f)))
                Box(Modifier.fillMaxHeight().width(2.dp).background(MaterialTheme.colorScheme.onSurface))
                if (m < 1f) Spacer(Modifier.fillMaxHeight().weight((1f - m).coerceIn(0.001f, 1f)))
            }
        }
    }
}

@Composable
private fun StatusBadge(text: String, colour: Color) {
    Surface(color = tintFor(colour), shape = Corner) {
        Text(text, fontSize = 12.sp, fontFamily = CapsFont, fontWeight = FontWeight.Medium, color = colour, modifier = Modifier.padding(horizontal = 8.dp, vertical = 2.dp))
    }
}

/** Where a value came from, in words under the choice's label (the web UI's Machine words). */
@Composable
private fun SourceLabel(source: String) {
    val words = when (source) {
        "measured" -> "Measured here"
        "derived" -> "Worked out"
        "policy" -> "Rule"
        "operator" -> "Your setting"
        "unprobed" -> "Not measured yet"
        else -> source
    }
    if (words.isNotEmpty()) Text(words, fontSize = 12.sp, color = if (source == "unprobed") warnColor() else MaterialTheme.colorScheme.onSurfaceVariant)
}

/** A badge's colour, from a device's role alone; its words come from the server. */
@Composable
private fun deviceColour(d: PlanDevice): Color = when (d.status) {
    "used" -> okColor()
    "refused", "unusable" -> MaterialTheme.colorScheme.error
    else -> MaterialTheme.colorScheme.onSurfaceVariant
}


/** What a failed call says: the dictionary's sentence, then the server's own message when it sent one. */
internal fun failed(what: String, e: Throwable): String = listOfNotNull(what, e.message?.takeIf { it.isNotBlank() }).joinToString(" ")
