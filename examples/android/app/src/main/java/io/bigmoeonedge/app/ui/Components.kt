package io.bigmoeonedge.app.ui

import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.Layout
import io.bigmoeonedge.app.data.Tone
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/** Shared UI atoms used by the screens. */

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun LabeledDropdown(label: String, options: List<String>, selected: Int, enabled: Boolean = true, onSelect: (Int) -> Unit) {
    var expanded by remember { mutableStateOf(false) }
    ExposedDropdownMenuBox(expanded = expanded, onExpandedChange = { if (enabled) expanded = it }) {
        OutlinedTextField(
            value = options.getOrElse(selected) { "" },
            onValueChange = {},
            readOnly = true,
            enabled = enabled,
            label = label.takeIf { it.isNotEmpty() }?.let { { Text(it) } },
            trailingIcon = { ExposedDropdownMenuDefaults.TrailingIcon(expanded = expanded) },
            modifier = Modifier.menuAnchor(MenuAnchorType.PrimaryNotEditable, enabled).fillMaxWidth(),
        )
        ExposedDropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
            options.forEachIndexed { i, opt ->
                DropdownMenuItem(text = { Text(opt) }, onClick = { onSelect(i); expanded = false })
            }
        }
    }
}

/** The ok and warn colours of the current appearance: what a state's colour is picked from. */
@Composable
fun okColor(): Color = tokens.ok

@Composable
fun warnColor(): Color = tokens.warn

/** The tint a state colour sits on in a badge or a banner, from the same token table. */
@Composable
fun tintFor(colour: Color): Color = with(tokens) {
    when (colour) {
        ok -> okTint
        warn -> warnTint
        err -> errTint
        accent, accentInk -> accentTint
        else -> colour.copy(alpha = 0.14f)
    }
}

/** A verdict's or a state's colour, from the tone a code picked; [Tone.NONE] is the muted text. */
@Composable
fun toneColor(t: Tone): Color = when (t) {
    Tone.OK -> okColor()
    Tone.WARN -> warnColor()
    Tone.ERR -> MaterialTheme.colorScheme.error
    Tone.NONE -> MaterialTheme.colorScheme.onSurfaceVariant
}

/** A small label on its colour's tint: a state, a source, a role. */
@Composable
fun Chip(text: String, colour: Color) {
    Surface(color = tintFor(colour), shape = Corner) {
        Text(
            text, fontSize = 12.sp, fontFamily = CapsFont, color = colour, maxLines = 1,
            modifier = Modifier.padding(horizontal = 8.dp, vertical = 2.dp),
        )
    }
}

/**
 * A card: a sheet on the desk, flat and framed by a hairline. One place, so every box on
 * every screen has the same corner and elevation.
 */
@Composable
fun BmoeCard(modifier: Modifier = Modifier, padding: Dp = 16.dp, colour: Color = tokens.surface, content: @Composable ColumnScope.() -> Unit) {
    Surface(
        color = colour,
        shape = SheetCorner,
        border = sheetBorder,
        modifier = modifier.fillMaxWidth(),
    ) {
        Column(Modifier.padding(padding), verticalArrangement = Arrangement.spacedBy(8.dp), content = content)
    }
}

/** A section title above a group of rows, as Material lists them. */
@Composable
fun SectionTitle(text: String, modifier: Modifier = Modifier) {
    Text(text, style = MaterialTheme.typography.titleSmall, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = modifier)
}

/** Small explanatory line under a control. One place, so the styling cannot drift. */
@Composable
fun Hint(text: String) {
    Text(text, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
}

@Composable
fun SwitchRow(label: String, description: String?, checked: Boolean, enabled: Boolean = true, onChange: (Boolean) -> Unit) {
    val dim = if (enabled) 1f else 0.38f // Material disabled-content alpha
    Row(
        Modifier.fillMaxWidth().padding(vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text(label, fontSize = 15.sp, color = MaterialTheme.colorScheme.onSurface.copy(alpha = dim))
            if (description != null) {
                Text(
                    description, fontSize = 12.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = dim),
                )
            }
        }
        Switch(checked = checked, onCheckedChange = onChange, enabled = enabled)
    }
}

/**
 * Where models are loaded or downloaded, the engine's state when that cannot happen, and the way
 * back: an engine that is down says why and offers to start, so nobody has to find Start engine in
 * Settings. While it starts (no reason yet) it says only that; a crash it came back from is said
 * once, until the next load, unless it ended a load, which the status line says.
 */
@Composable
fun EngineDown(engine: io.bigmoeonedge.app.engine.EngineUi) {
    val context = androidx.compose.ui.platform.LocalContext.current
    // A crash during a load is said by the status line, in the server's words (ServerInfo.lastLoad).
    engine.crashNote?.takeIf { engine.info?.lastLoad?.endedEngine != true }?.let { Text(it, color = tokens.muted, fontSize = 13.sp) }
    if (engine.serverUp) return
    val why = engine.serverError?.lineSequence()?.firstOrNull()?.take(120)
    if (why == null) {
        Text("Starting the engine…", color = tokens.muted, fontSize = 13.sp)
        return
    }
    TextWithAction(text = { Text(why, color = tokens.err, fontSize = 13.sp) }) {
        OutlinedButton(shape = Corner, onClick = { io.bigmoeonedge.app.engine.Engine.start(context) }) { Text("Start engine") }
    }
}

/**
 * What can be done about the thing above: its buttons, on lines of their own. Beside a text, buttons
 * take their width first and leave it the rest, which on a narrow screen or with large type is
 * nothing; here the text keeps the whole width, and buttons that do not fit side by side wrap.
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun Actions(modifier: Modifier = Modifier, align: Alignment.Horizontal = Alignment.Start, content: @Composable () -> Unit) {
    FlowRow(
        modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.spacedBy(8.dp, align),
        itemVerticalAlignment = Alignment.CenterVertically,
    ) { content() }
}

/**
 * A text with its one button: side by side where the text fits beside it or keeps at least half the
 * width, the button on the line below where it would not. Asked of what was measured, so it holds for
 * any screen, type size and wording.
 */
@Composable
internal fun TextWithAction(modifier: Modifier = Modifier, text: @Composable () -> Unit, action: @Composable () -> Unit) {
    Layout(contents = listOf(text, action), modifier = modifier.fillMaxWidth()) { (texts, actions), constraints ->
        val width = constraints.maxWidth
        val loose = constraints.copy(minWidth = 0, minHeight = 0)
        val buttons = actions.map { it.measure(loose) }
        val rest = width - (buttons.maxOfOrNull { it.width } ?: 0) - 8.dp.roundToPx()
        val beside = rest >= width / 2 || (rest > 0 && texts.all { it.maxIntrinsicWidth(constraints.maxHeight) <= rest })
        val lines = texts.map { it.measure(loose.copy(maxWidth = if (beside) rest else width)) }
        val textHeight = lines.sumOf { it.height }
        val buttonHeight = buttons.maxOfOrNull { it.height } ?: 0
        val height = if (beside) maxOf(textHeight, buttonHeight) else textHeight + buttonHeight
        layout(width, height) {
            var y = if (beside) (height - textHeight) / 2 else 0
            lines.forEach { it.placeRelative(0, y); y += it.height }
            buttons.forEach { it.placeRelative(width - it.width, if (beside) (height - it.height) / 2 else textHeight) }
        }
    }
}
