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
import io.bigmoeonedge.app.engine.PlanResult
import kotlinx.coroutines.launch
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.withStyle
import io.bigmoeonedge.app.engine.planModelName
import java.util.Locale

/**
 * The plan: what the hardware planner measured on this phone and what it decided for the chosen
 * model, read top down as the web UI reads it (docs/screens.md): one sentence and how it turned
 * out, where the memory goes, what each device does, the decisions grouped, the command. One
 * layout for every machine and the same one on every front-end: each block is a list of whatever
 * the plan holds. The plan itself lives in the engine state, which reads it again when a session
 * opens and when a turn ends, so this screen only draws it.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PlanScreen(modifier: Modifier = Modifier, onOpenSetting: (key: String) -> Unit = {}, onOpenModels: () -> Unit = {}) {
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
    val busy = engine.measuring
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
                title = { Text("Machine") },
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
                    modelName = modelName,
                    canApply = !busy,
                    onApply = {
                        val before = engine.config?.values.orEmpty()
                        applied = null
                        scope.launch {
                            Engine.applyPlan().onSuccess { c -> applied = appliedChanges(before, c.values, engine.params.orEmpty()) }
                                .onFailure { snackbar.showSnackbar(it.message ?: "could not apply") }
                        }
                    },
                    applied = applied,
                    canMeasure = canMeasure,
                    measuring = busy,
                    loading = loading,
                    onMeasure = { measure() },
                    reloadNeeded = engine.ready && cfg?.reloadRequired == true,
                    onOpenSetting = onOpenSetting,
                    onCopied = { scope.launch { snackbar.showSnackbar("Copied: the command and the planner's account") } },
                )
            }
            // With nothing loaded and no plan to show, the decisions the configuration carries from the
            // last applied plan, grouped the same way: the screen is never empty once a plan was made.
            val carried = cfg?.plan.orEmpty()
            if (engine.info?.model == null && carried.isNotEmpty() && (p == null || p.none || p.error.isNotEmpty() || !p.available)) {
                Text("Decisions from the last applied plan", style = MaterialTheme.typography.titleMedium)
                Hint("What the settings carry now; Measure shows the plan in full.")
                Decisions(carried, onOpenSetting)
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
    modelName: String,
    canApply: Boolean,
    onApply: () -> Unit,
    applied: List<AppliedChange>?,
    canMeasure: Boolean,
    measuring: Boolean,
    loading: Boolean,
    onMeasure: () -> Unit,
    reloadNeeded: Boolean,
    onOpenSetting: (String) -> Unit,
    onCopied: () -> Unit,
) {
    if (p.warning.isNotEmpty()) Text(p.warning, fontSize = 13.sp, color = MaterialTheme.colorScheme.tertiary)
    val f = planFigures(p)
    // The speed first and large, once: the figure the whole screen is about.
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        when {
            loading -> StatusBadge("From before this load", MaterialTheme.colorScheme.onSurfaceVariant)
            p.fromLastLoad -> StatusBadge("The loaded model runs this plan", okColor())
            p.cached -> StatusBadge("The last plan measured", MaterialTheme.colorScheme.onSurfaceVariant)
        }
        SpeedFigure(f, p.fromLastLoad)
        Text(p.sentence.ifEmpty { "Regime: ${p.regime}" }, style = MaterialTheme.typography.bodyLarge)
        if (p.machine.isNotEmpty()) Text(p.machine, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }

    // The machine as the model moves through it, top to bottom: storage, memory, what computes.
    Tile {
        MachineFlow(p, f, modelName)
    }

    HitsLine(f)
    if (p.notApplicable.isNotEmpty()) {
        Text("Decided, but not a setting this app can hold: ${p.notApplicable.joinToString("; ")}", fontSize = 12.sp, color = MaterialTheme.colorScheme.tertiary)
    }
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Button(shape = Corner, colors = primaryButtonColors(), onClick = onApply, enabled = canApply, modifier = Modifier.weight(1f).heightIn(min = 48.dp)) { Text("Apply plan") }
            OutlinedButton(shape = Corner, onClick = onMeasure, enabled = canMeasure, modifier = Modifier.weight(1f).heightIn(min = 48.dp)) {
                Text(if (measuring) "Measuring..." else "Measure again")
            }
        }
        Text("Values you set yourself are never changed.", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        applied?.let { changes ->
            if (changes.isEmpty()) {
                Text("Plan applied: every setting already had the plan's value.", fontSize = 13.sp, color = okColor())
            } else {
                Text("Plan applied. ${if (changes.size == 1) "One setting changed" else "${changes.size} settings changed"}:", fontSize = 13.sp, color = okColor())
                changes.forEach { c ->
                    Row(Modifier.fillMaxWidth().clickable { onOpenSetting(c.key) }.padding(vertical = 2.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        Text(c.label, fontSize = 13.sp, color = MaterialTheme.colorScheme.primary, modifier = Modifier.weight(1f))
                        Text("${c.from} → ${c.to}", style = FigureStyle, fontSize = 13.sp)
                    }
                }
            }
            if (reloadNeeded) Text("Some applied values need a model reload: Settings has the Reload.", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }

    Text("Choices", style = MaterialTheme.typography.titleMedium)
    Decisions(p.decisions, onOpenSetting)

    if (p.args.isNotEmpty()) Folded("Command") {
        SelectionContainer { Text("bmoe-cli " + p.args.joinToString(" "), fontFamily = MonoFont, fontSize = 11.sp) }
    }
    // The planner's whole account is not shown (every line of it has a worded twin above); it goes on
    // the clipboard with the command, for a bug report.
    val clipboard = LocalClipboardManager.current
    val uri = LocalUriHandler.current
    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        OutlinedButton(shape = Corner, onClick = { clipboard.setText(AnnotatedString(diagnosticText(p.args, p.explain))); onCopied() }, modifier = Modifier.weight(1f)) {
            Text("Copy diagnostic")
        }
        TextButton(shape = Corner, onClick = { runCatching { uri.openUri(PLANNING_DOC) } }, modifier = Modifier.weight(1f)) { Text("How the planner decides") }
    }
}

private const val PLANNING_DOC = "https://github.com/Helldez/BigMoeOnEdge/blob/main/docs/hardware-planning.md"

/** The machine's three roles keep one colour each on every screen (docs/design.md): series 1 to 3. */
private enum class Role { STORAGE, MEMORY, COMPUTE }

@Composable
private fun roleColour(r: Role): Color = tokens.series[r.ordinal]

/** The figure the screen is about: tokens a second, measured once the model answered, else expected. */
@Composable
private fun SpeedFigure(f: PlanFigures, fromLastLoad: Boolean) {
    val rate = f.measuredTokS ?: f.predictedTokS
    if (rate == null) {
        Text("No speed yet: it shows here once the model answers.", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        return
    }
    Row(verticalAlignment = Alignment.Bottom, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        Text(
            rateText(rate), style = MaterialTheme.typography.displayLarge.copy(fontSize = 56.sp, lineHeight = 60.sp, fontFeatureSettings = "tnum"),
            maxLines = 1,
        )
        Text(
            if (f.measuredTokS != null) "tokens a second, measured" else "tokens a second, expected",
            fontSize = 14.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.padding(bottom = 10.dp),
        )
    }
    when {
        f.measuredTokS != null && f.speedCheck != null ->
            Text("${f.speedCheck.badge} ${f.speedCheck.against}", fontSize = 13.sp, color = if (f.speedCheck.ok) okColor() else warnColor())
        f.measuredTokS != null && f.predictedTokS != null ->
            Text("${rateText(f.predictedTokS)} tokens a second expected under this plan", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        else -> Text(if (fromLastLoad) "Measured after the first answer" else "Measured after a load", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

/** Storage, then memory, then every device, joined by a connector in the colour of what flows down it. */
@Composable
private fun MachineFlow(p: PlanResult, f: PlanFigures, modelName: String) {
    Column {
        FlowNode(
            Role.STORAGE, "Storage",
            if (modelName.isNotEmpty()) "Holds $modelName" else "Holds the model",
        ) {}
        Connector(
            Role.STORAGE,
            if (p.declined) "The model is read from here once, as it loads."
            else "The parts of the model not in memory are read from here while it writes.",
        )
        val host = p.pools.firstOrNull { it.name == "host" } ?: p.pools.firstOrNull()
        FlowNode(
            Role.MEMORY,
            host?.let { if (it.capBytes > 0) "Memory, ${bytesLabel(it.capBytes)}" else it.label } ?: "Memory",
            host?.takeIf { it.estimated }?.let { "An even share of the devices' sum" }.orEmpty(),
            figure = f.heldBytes?.let { bytesLabel(it) }, figureUnit = "held",
        ) {
            if (host != null) MemoryPool(host, showTitle = false)
            p.pools.filter { it !== host }.forEach { MemoryPool(it, showTitle = true) }
        }
        if (p.devices.isNotEmpty() || p.devicesNoneText.isNotEmpty()) {
            Connector(Role.MEMORY, if (p.lanes.isNotEmpty()) p.lanes.joinToString(", ") { "${it.label} on ${it.on.joinToString(" and ")}" } else "")
            val scale = p.devices.maxOfOrNull { it.promptRatio }?.coerceAtLeast(1.0) ?: 1.0
            p.devices.forEachIndexed { i, d ->
                if (i > 0) Spacer(Modifier.height(12.dp))
                DeviceNode(d, scale)
            }
            if (p.devicesNoneText.isNotEmpty()) Text(p.devicesNoneText, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.padding(start = 26.dp, top = 6.dp))
        }
    }
}

/** One part of the machine: its role's square, its name and line, a figure at the end; what it holds under it. */
@Composable
private fun FlowNode(
    role: Role,
    title: String,
    line: String,
    figure: String? = null,
    figureUnit: String = "",
    faded: Boolean = false,
    content: @Composable ColumnScope.() -> Unit,
) {
    val alpha = if (faded) 0.55f else 1f
    Column(Modifier.fillMaxWidth().alpha(alpha), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Box(Modifier.size(12.dp).clip(RoundedCornerShape(3.dp)).background(if (faded) tokens.lineStrong else roleColour(role)))
            Column(Modifier.weight(1f)) {
                Text(title, style = MaterialTheme.typography.titleSmall)
                if (line.isNotEmpty()) Text(line, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            if (figure != null) {
                Row(verticalAlignment = Alignment.Bottom, horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(figure, style = FigureStyle.copy(fontFamily = DisplayFont, fontWeight = FontWeight.Bold, fontSize = 20.sp))
                    if (figureUnit.isNotEmpty()) Text(figureUnit, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.padding(bottom = 2.dp))
                }
            }
        }
        Column(Modifier.padding(start = 22.dp), verticalArrangement = Arrangement.spacedBy(6.dp), content = content)
    }
}

/** The line from one part down to the next, in the colour of the part it leaves, with what moves along it. */
@Composable
private fun Connector(from: Role, caption: String) {
    Row(Modifier.fillMaxWidth().heightIn(min = 28.dp).height(IntrinsicSize.Min), verticalAlignment = Alignment.CenterVertically) {
        Box(Modifier.width(12.dp).fillMaxHeight(), contentAlignment = Alignment.Center) {
            Box(Modifier.width(3.dp).fillMaxHeight().padding(vertical = 3.dp).clip(CircleShape).background(roleColour(from)))
        }
        Spacer(Modifier.width(10.dp))
        if (caption.isNotEmpty()) Text(caption, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.padding(vertical = 6.dp))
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
 * below, not by hue: memory keeps one colour.
 */
@Composable
private fun MemoryPool(pool: PlanPool, showTitle: Boolean) {
    val held = pool.rows.filter { !it.inTurn }
    val sum = held.sumOf { it.bytes }
    val whole = maxOf(pool.capBytes, sum).coerceAtLeast(1)
    val free = whole - sum
    val memory = roleColour(Role.MEMORY)
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        if (showTitle) {
            Row(Modifier.fillMaxWidth()) {
                Text(pool.label + if (pool.estimated) " (an even share of the devices' sum)" else "", fontSize = 14.sp, modifier = Modifier.weight(1f))
                if (pool.capBytes > 0) Text("of " + bytesLabel(pool.capBytes), fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        Row(Modifier.fillMaxWidth().height(12.dp), horizontalArrangement = Arrangement.spacedBy(2.dp)) {
            held.forEach { r ->
                val w = r.bytes.toFloat() / whole
                if (w > 0f) Box(Modifier.fillMaxHeight().weight(w).clip(RoundedCornerShape(1.dp)).background(memory))
            }
            if (free > 0) Box(Modifier.fillMaxHeight().weight(free.toFloat() / whole).clip(RoundedCornerShape(1.dp)).background(tokens.surface2))
        }
        held.forEach { r ->
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(r.label, fontSize = 13.sp, modifier = Modifier.weight(1f))
                if (r.locked) StatusBadge("locked", MaterialTheme.colorScheme.onSurfaceVariant)
                Text(bytesLabel(r.bytes), style = FigureStyle, fontSize = 13.sp)
            }
        }
        if (free > 0) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Free", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.weight(1f))
                Text(bytesLabel(free), style = FigureStyle, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        pool.rows.filter { it.inTurn }.forEach {
            Text("${it.label}: ${bytesLabel(it.bytes)} borrowed from the expert cache while a prompt runs, given back after.", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

/** A device as a compute part of the flow: faded when the run does not use it, its rate as a meter, its badge and why. */
@Composable
private fun DeviceNode(d: PlanDevice, scale: Double) {
    val used = d.status == "used"
    FlowNode(
        Role.COMPUTE, d.name,
        d.description.takeIf { it.isNotEmpty() && it != d.name }.orEmpty(),
        faded = !used,
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.weight(1f)) {
                Meter(if (d.promptRatio > 0) maxOf(0.02f, (d.promptRatio / scale).toFloat()) else 0f, if (used) roleColour(Role.COMPUTE) else tokens.lineStrong)
            }
            Spacer(Modifier.width(8.dp))
            StatusBadge(d.badge, deviceColour(d))
        }
        if (d.rateText.isNotEmpty()) Text(d.rateText, fontSize = 12.sp)
        Text(d.why, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

/** The three groups: the settings the plan decided, open; the ones it left and the notes, folded. */
@Composable
private fun Decisions(all: List<PlanDecision>, onOpenSetting: (String) -> Unit) {
    val by = all.groupBy { it.group.ifEmpty { "set" } }
    by["set"]?.let { rows ->
        Tile {
            GroupTitle("Set by the plan", rows.size)
            rows.forEachIndexed { i, d ->
                if (i > 0) HorizontalDivider(color = tokens.line)
                DecisionRow(d, onOpenSetting)
            }
        }
    }
    by["kept"]?.let { rows ->
        Folded("Left as is", "Settings the plan looked at and left as they were.", count = rows.size) { rows.forEach { DecisionRow(it, onOpenSetting) } }
    }
    by["notes"]?.let { rows ->
        Folded("Notes", "What the plan measured and weighed. None of these is a setting.", count = rows.size) { rows.forEach { DecisionRow(it, onOpenSetting) } }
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
private fun DecisionRow(d: PlanDecision, onOpenSetting: (String) -> Unit) {
    var open by remember { mutableStateOf(false) }
    var why by remember { mutableStateOf(false) }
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
                if (d.label.isNotEmpty() && d.group != "notes") {
                    Text("${d.label} in Settings", fontSize = 13.sp, color = MaterialTheme.colorScheme.primary, modifier = Modifier.clickable { onOpenSetting(d.knob) })
                }
            }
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

/** Binary units, as the web UI shows them, so a figure reads the same on both. */
private fun bytesLabel(bytes: Long): String {
    val units = listOf("B", "KiB", "MiB", "GiB", "TiB")
    var v = bytes.toDouble()
    var u = 0
    while (v >= 1024 && u < units.size - 1) {
        v /= 1024
        u++
    }
    return String.format(Locale.US, if (u == 0 || v >= 100) "%.0f %s" else "%.1f %s", v, units[u])
}
