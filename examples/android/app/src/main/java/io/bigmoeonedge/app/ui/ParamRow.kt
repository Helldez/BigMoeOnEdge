package io.bigmoeonedge.app.ui

import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.relocation.BringIntoViewRequester
import androidx.compose.foundation.relocation.bringIntoViewRequester
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Check
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import io.bigmoeonedge.app.engine.ConfigState
import io.bigmoeonedge.app.engine.ParamSpec
import io.bigmoeonedge.app.engine.PlanDecision
import io.bigmoeonedge.app.engine.automaticNow
import io.bigmoeonedge.app.engine.choiceOf
import io.bigmoeonedge.app.engine.paramValueFromText
import io.bigmoeonedge.app.engine.paramValueText
import io.bigmoeonedge.app.engine.tickedIn
import io.bigmoeonedge.app.engine.valueText
import io.bigmoeonedge.app.engine.withTick
import io.bigmoeonedge.app.text.Words
import kotlinx.coroutines.delay

/**
 * One setting, drawn the same way on Settings and the Wizard (the web UI's ParamField): its name,
 * whether the person set it, what it does, what more and less of it do, and one control. A switch
 * for on and off; a menu for the rest, Automatic first, then the values that fit this machine, then
 * one to type (or a file to pick); ticks for devices that may work together; a field for free text. A switch, a tick or a
 * menu saves at once, a typed value as
 * [TypedField] says. A row a link is [landing] on scrolls into view and is outlined. [why] adds the
 * plan's one-line reason for its value.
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
    // Say when the row is experimental or a debug aid.
    showLevel: Boolean = false,
    why: Boolean = false,
) {
    val value = cfg.value(spec.key)
    val mine = spec.key in cfg.userKeys
    val automatic = spec.automaticLabel.ifEmpty { Words.t("param.source.default") }
    val quiet = MaterialTheme.colorScheme.onSurfaceVariant
    val bring = remember { BringIntoViewRequester() }
    LaunchedEffect(landing) {
        if (!landing) return@LaunchedEffect
        delay(100) // the card and fold this row sits in were opened in the same frame: let them lay out
        bring.bringIntoView()
    }
    var mod = Modifier.fillMaxWidth().padding(vertical = 8.dp).bringIntoViewRequester(bring)
    if (landing) mod = mod.border(1.dp, tokens.accent, SmallCorner).padding(6.dp)
    Column(mod, verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(spec.label, fontSize = 15.sp, fontWeight = FontWeight.SemiBold, modifier = Modifier.weight(1f))
            if (!readOnly) Chip(if (mine) Words.t("param.source.you") else automatic, if (mine) MaterialTheme.colorScheme.primary else quiet)
            if (!readOnly && spec.type == "bool") Switch(checked = value == true, onCheckedChange = { onSet(it) })
        }
        if (readOnly) Text(paramValueText(value).substringAfterLast('/').ifEmpty { Words.t("param.none") }, fontSize = 13.sp, color = quiet)
        if (spec.help.isNotEmpty()) Text(spec.help, fontSize = 13.sp)
        if (!readOnly) spec.effects.forEach { (label, text) ->
            Text(
                buildAnnotatedString {
                    withStyle(SpanStyle(fontWeight = FontWeight.SemiBold)) { append("$label: ") }
                    append(text)
                },
                fontSize = 13.sp, color = quiet,
            )
        }
        if (!readOnly && spec.type != "bool") ValueControl(spec, value, mine, automatic, decision, onSet, onReset)
        if (why && !mine && decision != null && decision.brief.isNotEmpty()) {
            Text("${Words.t("param.why")} ${decision.brief}", fontSize = 13.sp, color = quiet)
        }
        if (!spec.multiple) choiceOf(spec, value)?.let { spec.choiceVerdicts[it.first] }?.second?.takeIf { it.isNotEmpty() }?.let {
            Text(it, fontSize = 13.sp, color = warnColor())
        }
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            if (showLevel && spec.level == "experimental") Chip(Words.t("param.level.experimental"), warnColor())
            if (showLevel && spec.level == "debug") Chip(Words.t("param.level.debug"), warnColor())
            if (spec.lossy) Chip(Words.t("param.lossy"), warnColor())
            if (spec.key in cfg.reloadKeys) Chip(Words.t("param.reload"), warnColor())
            Spacer(Modifier.weight(1f))
            if (!readOnly && mine && !spec.multiple) { // ticks have Automatic among them
                TextButton(shape = Corner, onClick = onReset, contentPadding = PaddingValues(horizontal = 8.dp)) {
                    Text(Words.t("param.backTo", "label" to automatic.lowercase()), fontSize = 13.sp)
                }
            }
        }
        if (spec.details.isNotEmpty()) {
            var more by remember(spec.key) { mutableStateOf(false) }
            if (more) Hint(spec.details)
            Text(
                if (more) "Less" else Words.t("param.more"), fontSize = 13.sp, color = MaterialTheme.colorScheme.primary,
                modifier = Modifier.clickable { more = !more }.padding(vertical = 4.dp),
            )
        }
    }
}

/** The menu of a row that lists choices, with the field its Custom entry opens; the field alone for free text. */
@Composable
private fun ValueControl(
    spec: ParamSpec,
    value: Any?,
    mine: Boolean,
    automatic: String,
    decision: PlanDecision?,
    onSet: (Any?) -> Unit,
    onReset: () -> Unit,
) {
    if (spec.choices.isEmpty() && !spec.file) {
        TypedField(spec, value, takeFocus = false, onSet = onSet, onDone = {})
        return
    }
    val now = if (mine) "" else automaticNow(spec, value, decision)
    val automaticText = if (now.isEmpty()) automatic else Words.t("param.automatic.now", "label" to automatic, "value" to now)
    if (spec.multiple) {
        Ticks(spec, value, mine, automaticText, onSet, onReset)
        return
    }
    var failure by remember(spec.key) { mutableStateOf("") }
    val import = if (spec.file) rememberGgufImport(onFailed = { failure = it }) { onSet(it.path) } else null
    var typing by remember(spec.key) { mutableStateOf(false) }
    val chosen = if (mine) choiceOf(spec, value) else null
    // Each entry: what it says, and what taking it does.
    val entries = buildList<Pair<String, () -> Unit>> {
        add(automaticText to { typing = false; onReset() })
        spec.choices.forEach { (v, label) ->
            val badge = spec.choiceVerdicts[v]?.first.orEmpty()
            add((if (badge.isEmpty()) label else "$label ($badge)") to { typing = false; onSet(paramValueFromText(spec, v)) })
        }
        // A value of the person's that is not on the list stays in it while it is theirs.
        if (mine && chosen == null) add(valueText(spec, value) to { typing = false })
        if (import != null) add(Words.t("param.file") to { failure = ""; import.pick() })
        else if (spec.custom) add(Words.t("param.custom") to { typing = true })
    }
    val at = when {
        typing -> entries.lastIndex
        !mine -> 0
        chosen != null -> spec.choices.indexOfFirst { it.first == chosen.first } + 1
        else -> spec.choices.size + 1
    }
    LabeledDropdown("", entries.map { it.first }, at) { i -> entries[i].second() }
    if (typing) TypedField(spec, value, takeFocus = true, onSet = onSet, onDone = { typing = false })
    if (import != null) ImportProgress(import)
    if (failure.isNotEmpty()) Text(failure, fontSize = 13.sp, color = MaterialTheme.colorScheme.error)
}

/**
 * Devices that may work together. Automatic ticked leaves them to the plan and shows what it holds;
 * cleared, they are the person's, starting from what was in force.
 */
@Composable
private fun Ticks(spec: ParamSpec, value: Any?, mine: Boolean, automaticText: String, onSet: (Any?) -> Unit, onReset: () -> Unit) {
    val ticked = tickedIn(spec, value)
    Column {
        TickRow(automaticText, !mine, true) { on -> if (on) onReset() else onSet(ticked.joinToString(",").ifEmpty { spec.emptyValue }) }
        spec.choices.forEach { (v, label) ->
            val verdict = spec.choiceVerdicts[v]
            val badge = verdict?.first.orEmpty()
            TickRow(if (badge.isEmpty()) label else "$label ($badge)", v in ticked, mine) { on -> onSet(withTick(spec, ticked, v, on)) }
            verdict?.second?.takeIf { it.isNotEmpty() }?.let { Text(it, fontSize = 13.sp, color = warnColor()) }
        }
        if (mine && ticked.isEmpty()) Hint(spec.emptyLabel)
    }
}

/** One of several choices that may hold together: the box and its words are one target. */
@Composable
private fun TickRow(label: String, checked: Boolean, enabled: Boolean, onChange: (Boolean) -> Unit) {
    Row(
        Modifier.fillMaxWidth().heightIn(min = 44.dp).toggleable(checked, enabled = enabled, role = Role.Checkbox, onValueChange = onChange),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Checkbox(checked = checked, onCheckedChange = null, enabled = enabled)
        Text(label, fontSize = 14.sp, color = MaterialTheme.colorScheme.onSurface.copy(alpha = if (enabled) 1f else 0.6f))
    }
}

/**
 * A number (or `auto`, where the row accepts it) or free text. Saved by the check beside the field,
 * shown while the typed text differs from the saved value, by Done, or when the field is left. Never
 * on a pause: a pause saves a value still being typed ("0" on the way to "0.5"). [onDone] once a
 * value is saved or left as it was.
 */
@Composable
private fun TypedField(spec: ParamSpec, value: Any?, takeFocus: Boolean, onSet: (Any?) -> Unit, onDone: () -> Unit) {
    val saved = paramValueText(value)
    var text by remember(spec.key, value) { mutableStateOf(saved) }
    var error by remember(spec.key) { mutableStateOf<String?>(null) }
    var wasFocused by remember(spec.key) { mutableStateOf(false) }
    // What was last sent: Done and the focus it takes away save a value once.
    var sent by remember(spec.key, value) { mutableStateOf(saved) }
    val focus = remember { FocusRequester() }
    LaunchedEffect(takeFocus) { if (takeFocus) runCatching { focus.requestFocus() } }
    fun commit() {
        if (text != sent) {
            val v = paramValueFromText(spec, text)
            val n = (v as? Number)?.toDouble()
            error = when {
                v == null -> if (spec.acceptsAuto) Words.t("settings.notNumber.auto") else Words.t("settings.notNumber")
                n != null && spec.min != null && n < spec.min -> Words.t("settings.atLeast", "min" to paramValueText(spec.min))
                n != null && spec.max != null && n > spec.max -> Words.t("settings.atMost", "max" to paramValueText(spec.max))
                else -> null
            }
            if (error != null) return
            sent = text
            onSet(v)
        }
        onDone()
    }
    OutlinedTextField(
        value = text,
        onValueChange = { text = it; error = null },
        suffix = spec.unit?.let { { Text(it, fontSize = 12.sp) } },
        isError = error != null,
        supportingText = error?.let { { Text(it) } },
        // Compose keeps the focus when the person taps beside the field or leaves the screen, so
        // Done and the focus alone could lose a typed value: the check saves it in one tap.
        trailingIcon = if (text != sent) {
            { IconButton(onClick = { commit() }) { Icon(Icons.Filled.Check, contentDescription = Words.t("param.save")) } }
        } else null,
        singleLine = spec.type != "text",
        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Done),
        keyboardActions = KeyboardActions(onDone = { commit() }),
        // Only a focus lost with something typed saves: the first report is "not focused", and the
        // menu this field opened from moves the focus while it closes.
        modifier = Modifier.fillMaxWidth().focusRequester(focus).onFocusChanged {
            if (wasFocused && !it.isFocused && text != sent) commit()
            wasFocused = it.isFocused
        },
    )
}
