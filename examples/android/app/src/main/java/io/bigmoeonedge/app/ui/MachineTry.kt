package io.bigmoeonedge.app.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import io.bigmoeonedge.app.data.tokSText
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.engine.ParamSpec
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.engine.PlanDecision
import io.bigmoeonedge.app.engine.PlanEffect
import io.bigmoeonedge.app.engine.PlanQuestions
import io.bigmoeonedge.app.engine.PlanTry
import io.bigmoeonedge.app.engine.RunEntry
import io.bigmoeonedge.app.engine.paramValueFromText
import io.bigmoeonedge.app.text.Words
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt

/**
 * One decision opened to change, as the web UI's DecisionStep: a value to try, what the plan says it
 * does (speed, memory, quality, what else moves), and the choice to keep it as the person's own
 * setting or give it back to the plan. The planner prices the value on the facts it measured
 * (`POST /api/plan/try`); nothing is kept until Keep this.
 */
@Composable
internal fun TryDecision(spec: ParamSpec, d: PlanDecision, yours: Boolean, onDone: (String) -> Unit) {
    val scope = rememberCoroutineScope()
    var open by remember(spec.key) { mutableStateOf(false) }
    var draft by remember(spec.key) { mutableStateOf(d.value) }
    var tried by remember(spec.key) { mutableStateOf<PlanTry?>(null) }
    var busy by remember(spec.key) { mutableStateOf(false) }
    var error by remember(spec.key) { mutableStateOf("") }
    if (!open) {
        TextButton(shape = Corner, onClick = { open = true; draft = d.value; tried = null; error = "" }, contentPadding = PaddingValues(horizontal = 0.dp)) {
            Text(Words.t("machine.change"), fontSize = 13.sp)
        }
        return
    }
    // A value settles a moment after the last change, then the plan is asked: the answer follows the typing.
    LaunchedEffect(draft) {
        if (draft.isEmpty() || draft == d.value) return@LaunchedEffect
        delay(TRY_SETTLE_MS)
        val v = paramValueFromText(spec, draft) ?: return@LaunchedEffect
        busy = true
        error = ""
        PlanQuestions.tryValue(spec.key, v).onSuccess { tried = it }.onFailure { tried = null; error = it.message.orEmpty() }
        busy = false
    }
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        if (spec.help.isNotEmpty()) Text(spec.help, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        TryValue(spec, draft) { draft = it }
        if (busy && tried == null) Text(Words.t("machine.asking"), fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        if (error.isNotEmpty()) Text(error, fontSize = 13.sp, color = MaterialTheme.colorScheme.error)
        tried?.let { t ->
            Text("${Words.t("machine.wouldBe")} ${t.sentence}", fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
            EffectList(t.effects)
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
            Button(shape = Corner, colors = primaryButtonColors(), enabled = !busy && tried != null && draft != d.value, onClick = {
                val v = paramValueFromText(spec, draft) ?: return@Button
                busy = true
                scope.launch {
                    ConfigSaves.save(mapOf(spec.key to v))
                        .onSuccess { open = false; onDone(Words.t("machine.kept", "label" to spec.label)) }
                        .onFailure { error = failed(Words.t("settings.saveFailed"), it) }
                    busy = false
                }
            }) { Text(Words.t("machine.keep")) }
            if (yours) OutlinedButton(shape = Corner, enabled = !busy, onClick = {
                busy = true
                scope.launch {
                    ConfigSaves.save(emptyMap(), listOf(spec.key))
                        .onSuccess { open = false; onDone(Words.t("machine.reset", "label" to spec.label)) }
                        .onFailure { error = failed(Words.t("settings.saveFailed"), it) }
                    busy = false
                }
            }) { Text(Words.t("machine.backToAuto")) }
            TextButton(shape = Corner, onClick = { open = false }) { Text(Words.t("machine.cancel")) }
        }
        if (spec.lossy) Text(Words.t("machine.lossy"), fontSize = 12.sp, color = warnColor())
    }
}

/** How long a tried value must stay put before the plan is asked: the web UI's. */
private const val TRY_SETTLE_MS = 350L

/**
 * A value to try for one parameter, drawn from its row in the parameter table (the web UI's
 * TryValue): on/off, one of its choices, several of them, or a number or text with its specials.
 */
@Composable
private fun TryValue(spec: ParamSpec, value: String, onChange: (String) -> Unit) {
    when {
        spec.type == "bool" -> Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            FilterChip(selected = value == "true", onClick = { onChange("true") }, label = { Text(Words.t("machine.on")) })
            FilterChip(selected = value == "false", onClick = { onChange("false") }, label = { Text(Words.t("machine.off")) })
        }
        spec.choices.isNotEmpty() && spec.multiple -> Column {
            val ticked = value.split(',').filter { it.isNotEmpty() }
            spec.choices.forEach { (v, label) ->
                Row(Modifier.fillMaxWidth().clickable {
                    val next = if (v in ticked) ticked - v else ticked + v
                    onChange(if (next.isEmpty()) spec.emptyValue else next.joinToString(","))
                }, verticalAlignment = Alignment.CenterVertically) {
                    Checkbox(checked = v in ticked, onCheckedChange = null)
                    Text(label, fontSize = 14.sp)
                }
            }
        }
        spec.choices.isNotEmpty() -> {
            val idx = spec.choices.indexOfFirst { it.first == value }.coerceAtLeast(0)
            LabeledDropdown(spec.label, spec.choices.map { it.second }, idx) { i -> onChange(spec.choices[i].first) }
        }
        else -> Column {
            OutlinedTextField(
                value = value, onValueChange = onChange, singleLine = true, label = { Text(spec.label) },
                suffix = spec.unit?.let { { Text(it, fontSize = 12.sp) } }, modifier = Modifier.fillMaxWidth(),
            )
            if (spec.special.isNotEmpty()) Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                spec.special.forEach { (v, label) -> TextButton(shape = Corner, onClick = { onChange(v) }) { Text(label, fontSize = 12.sp) } }
            }
        }
    }
}

/**
 * What a tried change does, as the server worded it (the web UI's EffectList): speed against the
 * automatic plan, memory against what may be held, the answers' quality, and the settings the plan
 * moved around it.
 */
@Composable
private fun EffectList(effects: List<PlanEffect>) {
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        effects.forEach { e ->
            val colour = when (e.tone) {
                "err" -> MaterialTheme.colorScheme.error
                "warn" -> warnColor()
                "ok" -> okColor()
                else -> Color.Unspecified
            }
            Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Text(e.text, fontSize = 13.sp, color = colour)
                if (e.code == "speed" && e.before > 0 && e.after > 0) {
                    val top = maxOf(e.before, e.after)
                    LinearProgressIndicator(progress = { (e.before / top).toFloat() }, color = MaterialTheme.colorScheme.outline, modifier = Modifier.fillMaxWidth().height(4.dp))
                    LinearProgressIndicator(progress = { (e.after / top).toFloat() }, color = colour.takeIf { it != Color.Unspecified } ?: MaterialTheme.colorScheme.primary, modifier = Modifier.fillMaxWidth().height(4.dp))
                }
                e.moved.forEach { m -> Text("${m.label}: ${m.before} → ${m.after}", style = FigureStyle, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant) }
            }
        }
    }
}

/**
 * The runs this server made, newest first (the web UI's RecentRuns): the model, whether the plan set
 * it up or the person changed something, and the speed it was expected at against the speed it
 * wrote at. Asked again after every finished answer.
 */
@Composable
internal fun RecentRuns() {
    val engine by Engine.state.collectAsStateWithLifecycle()
    var runs by remember { mutableStateOf<List<RunEntry>?>(null) }
    LaunchedEffect(engine.turnsDone, engine.info?.model?.path, engine.serverUp) { runs = PlanQuestions.runs().getOrDefault(emptyList()) }
    val list = runs ?: return
    if (list.isEmpty()) {
        Text(Words.t("machine.runs.none"), fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        return
    }
    val stamp = remember { SimpleDateFormat("d MMM HH:mm", Locale.getDefault()) }
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        list.forEachIndexed { i, r ->
            if (i > 0) HorizontalDivider(color = tokens.line)
            Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Column(Modifier.weight(1f)) {
                        Text(r.model, fontSize = 14.sp, fontWeight = FontWeight.SemiBold, maxLines = 1)
                        Text(stamp.format(Date(r.started * 1000)), fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    StatusBadgeSmall(if (r.auto) Words.t("machine.runs.auto") else Words.t("machine.runs.manual"), if (r.auto) okColor() else MaterialTheme.colorScheme.onSurfaceVariant)
                }
                val expected = if (r.predictedTokS > 0) tokSText(r.predictedTokS) else "-"
                val measured = if (r.measuredTokS > 0) tokSText(r.measuredTokS) else "-"
                val pace = if (r.predictedTokS > 0 && r.measuredTokS > 0) ((r.measuredTokS / r.predictedTokS - 1) * 100).roundToInt() else null
                Text(
                    "${Words.t("machine.runs.expected")} $expected, ${Words.t("machine.runs.measured")} $measured" +
                        (pace?.let { " (${if (it >= 0) "+" else ""}$it%)" } ?: ""),
                    style = FigureStyle, fontSize = 12.sp,
                )
                if (r.changed.isNotEmpty()) Text(r.changed.joinToString(", ") { "${it.label}: ${it.valueText}" }, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        Text(Words.t("machine.runs.note"), fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

@Composable
private fun StatusBadgeSmall(text: String, colour: Color) {
    Text(text, fontSize = 11.sp, color = colour)
}
