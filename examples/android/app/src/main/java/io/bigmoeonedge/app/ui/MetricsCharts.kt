package io.bigmoeonedge.app.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import io.bigmoeonedge.app.data.AppPrefs
import io.bigmoeonedge.app.data.ConfigGlossary
import io.bigmoeonedge.app.data.Csv
import io.bigmoeonedge.app.data.EngineLog
import io.bigmoeonedge.app.data.PreambleFacts
import io.bigmoeonedge.app.data.MetricColumns
import io.bigmoeonedge.app.data.fmt
import io.bigmoeonedge.app.data.pearson
import io.bigmoeonedge.app.data.runTitle
import io.bigmoeonedge.app.data.shareCsv
import io.bigmoeonedge.app.chat.TurnFigures
import io.bigmoeonedge.app.text.Words
import io.bigmoeonedge.app.data.breakdown
import io.bigmoeonedge.app.engine.Engine
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.abs


// The views over one record or two: its rows, two records on one axis, one record's columns against each other.

@OptIn(ExperimentalFoundationApi::class)
@Composable
internal fun CsvView(file: File, modifier: Modifier) {
    val glossary = rememberGlossary()
    // One row per token — thousands at worst, ~112 bytes each — so the whole file fits in memory
    // and there is nothing to gain from streaming it.
    val csv = remember(file) { Csv.read(file) }
    // One horizontal scroll shared by the header and every row, so the columns stay aligned. Each
    // scrollable Row observes and mutates this one state, so dragging any of them moves them all.
    val hscroll = rememberScrollState()
    // Held here rather than inside the lazy item so scrolling the config card off-screen does not
    // collapse it again.
    var showConfig by remember(file) { mutableStateOf(false) }
    // The whole view is one vertical scroller. The config card, the per-turn summaries and the
    // caption are lazy items, NOT a fixed block above the list — a fixed block grows one summary
    // card per turn and eventually pushes the last token rows off-screen with nothing able to
    // reach them (#53). As items they scroll away with the content; the column header stays put via
    // stickyHeader.
    LazyColumn(modifier.fillMaxSize()) {
        // What the run was, before what it did. A file whose configuration is unknown is a file
        // whose numbers cannot be compared to anything.
        if (csv.info.isNotEmpty()) {
            item {
                Surface(color = MaterialTheme.colorScheme.primaryContainer, modifier = Modifier.fillMaxWidth()) {
                    Column(Modifier.padding(10.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                        Text(csv.label(glossary), fontSize = 12.sp, fontWeight = FontWeight.Medium)
                        // The session's facts at a glance, as the server reported them at load.
                        Text(
                            PreambleFacts.all.filter { it.key != PreambleFacts.MODEL }
                                .mapNotNull { f -> csv.info[f.key]?.let { "${f.label} ${glossary.value(f.key, it)}" } }
                                .joinToString(", "),
                            fontSize = 11.sp,
                        )
                        // The lines above are a glance, not the record: they name a handful of
                        // settings out of the thirty-odd the preamble carries, and the ones they
                        // leave out (expert dropping above all, which changes the OUTPUT and not
                        // just the speed) are the ones a saved run is least able to state
                        // otherwise. Everything the file says is one tap away, and stays one tap
                        // away as the engine grows knobs. See #136.
                        val rows = remember(csv, glossary) { glossary.rows(csv.info) }
                        TextButton(shape = Corner,
                            onClick = { showConfig = !showConfig },
                            contentPadding = PaddingValues(horizontal = 4.dp, vertical = 0.dp),
                        ) {
                            Text(
                                if (showConfig) Words.t("action.hideDetails")
                                else Words.tp("metrics.records.config.show", rows.size),
                                fontSize = 11.sp,
                            )
                        }
                        if (showConfig) ConfigRows(rows, MaterialTheme.colorScheme.primary, emptySet())
                    }
                }
                Spacer(Modifier.height(4.dp))
            }
        }
        items(csv.summaries) { s ->
            Surface(color = MaterialTheme.colorScheme.surfaceVariant, modifier = Modifier.fillMaxWidth()) {
                Text(
                    s.removePrefix("# summary ").replace(" ", "   "),
                    fontFamily = MonoFont, fontSize = 11.sp,
                    modifier = Modifier.padding(10.dp),
                )
            }
            Spacer(Modifier.height(4.dp))
        }
        item {
            Text(
                Words.t("metrics.records.rows", "n" to csv.rows.size, "columns" to csv.header.size),
                fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 10.dp, vertical = 4.dp),
            )
        }
        // The column header pins to the top of the list as the rows scroll under it. Wrapped in an
        // opaque Surface so the token rows do not show through it, and carrying the shared hscroll
        // so it slides sideways in lockstep with the rows.
        stickyHeader {
            Surface(color = MaterialTheme.colorScheme.surface, modifier = Modifier.fillMaxWidth()) {
                Column {
                    Row(Modifier.horizontalScroll(hscroll).padding(horizontal = 8.dp)) {
                        csv.header.forEach { h -> Cell(h, bold = true) }
                    }
                    HorizontalDivider()
                }
            }
        }
        items(csv.rows) { r ->
            Row(Modifier.horizontalScroll(hscroll).padding(horizontal = 8.dp)) { r.forEach { v -> Cell(v) } }
        }
    }
}

@Composable
private fun Cell(text: String, bold: Boolean = false) {
    Text(
        text,
        fontFamily = MonoFont,
        fontSize = 11.sp,
        fontWeight = if (bold) FontWeight.Bold else FontWeight.Normal,
        maxLines = 1,
        modifier = Modifier.width(88.dp).padding(vertical = 3.dp, horizontal = 2.dp),
    )
}

// ── compare ─────────────────────────────────────────────────────────────────────────────────────

@Composable
internal fun CompareView(fa: File, fb: File, modifier: Modifier) {
    val glossary = rememberGlossary()
    val a = remember(fa) { Csv.read(fa) }
    val b = remember(fb) { Csv.read(fb) }
    // Only columns both files actually have: plotting a series against a blank is not a comparison.
    val metrics = remember(a, b) { a.plottable().filter { it in b.plottable() } }
    // Open on a column that actually moves. This used to default to cache_budget_mib, back when a
    // governor made it move under pressure; the budget is fixed for a run now, so that default
    // opened the view on a flat line. The hit rate is what a config change shows up in first.
    var metric by remember(metrics) {
        mutableStateOf(metrics.firstOrNull { it == "cache_hit_pct" } ?: metrics.firstOrNull() ?: "")
    }
    var expanded by remember { mutableStateOf(false) }

    val colorA = MaterialTheme.colorScheme.primary
    val colorB = MaterialTheme.colorScheme.error

    if (metrics.isEmpty()) {
        Box(modifier.fillMaxSize().padding(12.dp)) { Text(Words.t("metrics.records.compare.none"), fontSize = 13.sp) }
        return
    }

    // The content is taller than the screen (chart + legends + two full configs), so it scrolls.
    val changed = remember(a, b) { (a.info.keys + b.info.keys).filter { a.info[it] != b.info[it] }.toSet() }
    Column(
        modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Box {
            OutlinedButton(shape = Corner, onClick = { expanded = true }) { Text(columnLabel(metric)) }
            DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
                metrics.forEach { m ->
                    DropdownMenuItem(
                        text = { Text(columnLabel(m), fontSize = 13.sp) },
                        onClick = { metric = m; expanded = false },
                    )
                }
            }
        }
        FieldNote(metric)

        val sa = a.column(metric).orEmpty()
        val sb = b.column(metric).orEmpty()
        LineChart(sa, sb, colorA, colorB, Modifier.fillMaxWidth().height(240.dp))

        Legend(fa.name, a.label(glossary), colorA, sa)
        Legend(fb.name, b.label(glossary), colorB, sb)
        Text(Words.t("metrics.records.compare.axes"), fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        // The full configuration of each run, changed settings highlighted — not just the diff, so a
        // setting that stayed the same (was dense=warm in both?) is still there to read.
        Text(Words.t("metrics.records.config"), fontSize = 13.sp, fontWeight = FontWeight.Bold)
        FullConfig(a, colorA, changed)
        FullConfig(b, colorB, changed)
    }
}

@Composable
private fun Legend(name: String, label: String, color: Color, series: List<Float?>) {
    val vals = series.filterNotNull()
    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Canvas(Modifier.size(12.dp).padding(top = 3.dp)) { drawRect(color) }
        Column {
            // The configuration first, the file name second: which run this is matters more than
            // what it happens to be called.
            if (label.isNotEmpty()) Text(label, fontSize = 11.sp, fontWeight = FontWeight.Medium)
            Text(name, fontFamily = MonoFont, fontSize = 10.sp, maxLines = 1,
                 color = MaterialTheme.colorScheme.onSurfaceVariant)
            Text(
                if (vals.isEmpty()) Words.t("metrics.records.nothing") else
                    Words.t("metrics.records.range", "min" to fmt(vals.min()), "mean" to fmt(vals.average().toFloat()), "max" to fmt(vals.max())),
                fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

/** The parameter table as the preamble's glossary; empty (raw key names) until the engine answers. */
@Composable
internal fun rememberGlossary(): ConfigGlossary {
    val engine by Engine.state.collectAsStateWithLifecycle()
    return remember(engine.params) { ConfigGlossary(engine.params.orEmpty()) }
}

/**
 * The complete run configuration of one file — every field from the preamble, present or absent.
 * `changed` marks the settings that differ from the other file, so "what changed" is still obvious
 * without hiding "what did not".
 */
@Composable
private fun FullConfig(csv: Csv, accent: Color, changed: Set<String>) {
    val glossary = rememberGlossary()
    if (csv.info.isEmpty()) {
        Text(Words.t("metrics.records.config.unknown"),
             fontSize = 11.sp, color = MaterialTheme.colorScheme.error)
        return
    }
    Surface(color = MaterialTheme.colorScheme.surfaceVariant, modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(10.dp), verticalArrangement = Arrangement.spacedBy(3.dp)) {
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = androidx.compose.ui.Alignment.CenterVertically) {
                Canvas(Modifier.size(12.dp)) { drawRect(accent) }
                Text(csv.info["model"] ?: "", fontSize = 12.sp, fontWeight = FontWeight.Bold, maxLines = 1)
            }
            ConfigRows(glossary.rows(csv.info), accent, changed)
        }
    }
}

/**
 * Every configuration row of one run, [changed] ones highlighted in [accent]. Shared by the single
 * file view and the compare view so the two can never disagree about what a file says it was.
 */
@Composable
private fun ConfigRows(rows: List<Triple<String, String, String>>, accent: Color, changed: Set<String>) {
    rows.forEach { (key, label, value) ->
        val isChanged = key in changed
        Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            Text("$label:", fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                 modifier = Modifier.weight(1f))
            Text(
                value,
                fontSize = 11.sp,
                fontFamily = MonoFont,
                // A changed setting is the reason to be here; make it the thing the eye lands on.
                fontWeight = if (isChanged) FontWeight.Bold else FontWeight.Normal,
                color = if (isChanged) accent else MaterialTheme.colorScheme.onSurface,
            )
        }
    }
}

/**
 * One series as a stroked path, mapped into the y range [lo]..[hi] over [n] x slots.
 *
 * Where that range comes from is the entire difference between the two charts here — one shared
 * range for the two-file compare, a per-series range for the correlate overlay — so it stays with
 * the caller. What they share is this: a null is a gap, and a gap is never bridged, because a line
 * interpolated across missing data is a lie about data that isn't there.
 */
private fun DrawScope.drawSeries(values: List<Float?>, n: Int, lo: Float, hi: Float, color: Color) {
    val span = (hi - lo).takeIf { it > 1e-6f } ?: 1f
    val path = Path()
    var started = false
    values.forEachIndexed { i, v ->
        if (v == null) return@forEachIndexed
        val px = size.width * i / (n - 1).toFloat()
        val py = size.height - (v - lo) / span * size.height
        if (started) path.lineTo(px, py) else { path.moveTo(px, py); started = true }
    }
    if (started) drawPath(path, color, style = Stroke(width = 3f))
}

/**
 * Two series on one pair of axes, drawn by hand rather than by pulling in a charting library for a
 * single plot. Both share one y range: two auto-scaled axes would make any two runs look alike,
 * which is the opposite of the job.
 */
@Composable
private fun LineChart(a: List<Float?>, b: List<Float?>, colorA: Color, colorB: Color, modifier: Modifier) {
    val grid = MaterialTheme.colorScheme.outlineVariant
    val all = (a + b).filterNotNull()
    if (all.isEmpty()) {
        Box(modifier) { Text(Words.t("metrics.records.nothing"), fontSize = 12.sp) }
        return
    }
    var lo = all.min()
    var hi = all.max()
    if (hi - lo < 1e-6f) { hi += 1f; lo -= 1f } // a flat series is a fact, not a divide-by-zero
    val n = maxOf(a.size, b.size, 2)

    Canvas(modifier) {
        // Three gridlines: enough to read a level off, few enough not to be a cage.
        listOf(0f, 0.5f, 1f).forEach { t ->
            val yy = size.height * t
            drawLine(grid, Offset(0f, yy), Offset(size.width, yy), strokeWidth = 1f)
        }
        // One range for both — that shared scale IS the comparison.
        drawSeries(a, n, lo, hi, colorA)
        drawSeries(b, n, lo, hi, colorB)
    }
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text(fmt(lo), fontSize = 10.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        Text(fmt(hi), fontSize = 10.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

// ── correlate: one file's own columns, normalized, on one axis ──────────────────────────────────

/**
 * Overlays several of a file's columns after squashing each to 0..1, so their SHAPES can be
 * compared even though their units cannot. The question it answers is "when this rises, does that
 * rise too" — e.g. does rss_anon fall exactly as majflt spikes, which says the faults are the cache
 * being taken and not the model. A Pearson r against the first-picked column puts a number on it.
 *
 * Normalization is per-column min..max: it discards magnitude on purpose. A flat line means the
 * column did not vary, not that it was zero — the legend keeps the real min/max so nothing is lost.
 */
@Composable
internal fun CorrelateView(file: File, modifier: Modifier) {
    val csv = remember(file) { Csv.read(file) }
    val cols = remember(csv) { csv.plottable() }
    // Start on the memory war: the token time, what the system made the engine read again (majflt),
    // and how much of the shared weights survived (dense_resident_frac), which is what tells "the
    // faults are the model" apart from "the faults are the cache".
    var chosen by remember(cols) {
        mutableStateOf(
            cols.filter { it in setOf("wall_ms", "majflt", "dense_resident_frac") }.ifEmpty { cols.take(2) }
        )
    }
    var expanded by remember { mutableStateOf(false) }

    val palette = listOf(
        MaterialTheme.colorScheme.primary,
        MaterialTheme.colorScheme.error,
        MaterialTheme.colorScheme.tertiary,
        MaterialTheme.colorScheme.secondary,
        MaterialTheme.colorScheme.inversePrimary,
    )

    if (cols.isEmpty()) {
        Box(modifier.fillMaxSize().padding(12.dp)) { Text(Words.t("metrics.records.nothing"), fontSize = 13.sp) }
        return
    }
    Column(
        modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        if (csv.info.isNotEmpty()) Text(csv.label(rememberGlossary()), fontSize = 12.sp, fontWeight = FontWeight.Medium)

        Box {
            OutlinedButton(shape = Corner, onClick = { expanded = true }) { Text(Words.t("metrics.records.correlate.pick", "n" to chosen.size)) }
            DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
                cols.forEach { c ->
                    DropdownMenuItem(
                        text = {
                            Row(verticalAlignment = androidx.compose.ui.Alignment.CenterVertically) {
                                Checkbox(checked = c in chosen, onCheckedChange = null)
                                Spacer(Modifier.width(6.dp))
                                Text(columnLabel(c), fontSize = 13.sp)
                            }
                        },
                        // Cap at the palette size: more lines than colours is not a chart, it is a knot.
                        onClick = {
                            chosen = if (c in chosen) chosen - c
                            else if (chosen.size < palette.size) chosen + c else chosen
                        },
                    )
                }
            }
        }

        val series = chosen.map { it to (csv.column(it) ?: emptyList()) }
        MultiLineChart(series.map { it.second }, palette, Modifier.fillMaxWidth().height(240.dp))

        // Pearson r of every series against the first-picked one — the pivot. |r|→1 is tight
        // correlation, sign says direction, ~0 says the two move independently.
        val pivot = series.firstOrNull()
        chosen.forEachIndexed { i, name ->
            val col = MetricColumns.label(name)
            val vals = series[i].second.filterNotNull()
            val r = if (pivot != null && i > 0) pearson(pivot.second, series[i].second) else null
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Canvas(Modifier.size(12.dp).padding(top = 3.dp)) { drawRect(palette[i % palette.size]) }
                Column {
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        Text(col ?: name, fontSize = 12.sp, fontWeight = FontWeight.Bold)
                        if (i == 0) Text(Words.t("metrics.records.correlate.pivot"), fontSize = 11.sp, color = MaterialTheme.colorScheme.primary)
                        else if (r != null) Text(Words.t("metrics.records.r.value", "r" to fmt(r), "words" to corrWord(r)), fontSize = 11.sp, fontWeight = FontWeight.Medium)
                    }
                    if (col != null) Text(name, fontFamily = MonoFont, fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    if (vals.isNotEmpty()) Text(
                        Words.t("metrics.records.range", "min" to fmt(vals.min()), "mean" to fmt(vals.average().toFloat()), "max" to fmt(vals.max())),
                        fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }
        }
        Text(Words.t("metrics.records.correlate.axes"), fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        // The run this file came from, in full — the correlations mean nothing without knowing the
        // configuration that produced them.
        Text(Words.t("metrics.records.config"), fontSize = 13.sp, fontWeight = FontWeight.Bold)
        FullConfig(csv, MaterialTheme.colorScheme.primary, emptySet())
    }
}

/** How to say a correlation out loud, so the number is not the only cue. */
private fun corrWord(r: Float): String = when {
    abs(r) >= 0.8f -> if (r > 0) Words.t("metrics.records.r.together") else Words.t("metrics.records.r.opposite")
    abs(r) >= 0.4f -> if (r > 0) Words.t("metrics.records.r.looseTogether") else Words.t("metrics.records.r.looseOpposite")
    else -> Words.t("metrics.records.r.none")
}

/**
 * N series on one axis, each independently normalized to 0..1. Unlike the two-file compare (one
 * shared scale, because there the magnitudes ARE the comparison), here the magnitudes are unlike by
 * construction — cache_budget in GiB against dense_resident_frac in [0,1] — so each gets its own scale
 * and only the shapes are claimed to line up.
 */
@Composable
private fun MultiLineChart(series: List<List<Float?>>, palette: List<Color>, modifier: Modifier) {
    val grid = MaterialTheme.colorScheme.outlineVariant
    if (series.all { it.filterNotNull().isEmpty() }) {
        Box(modifier) { Text(Words.t("metrics.records.nothing"), fontSize = 12.sp) }
        return
    }
    val n = maxOf(series.maxOfOrNull { it.size } ?: 2, 2)
    // Per-series min/max, computed once: normalization is min..max within each column.
    val ranges = series.map { s -> s.filterNotNull().let { v -> (v.minOrNull() ?: 0f) to (v.maxOrNull() ?: 1f) } }

    Canvas(modifier) {
        val w = size.width; val h = size.height
        listOf(0f, 0.5f, 1f).forEach { t -> drawLine(grid, Offset(0f, h * t), Offset(w, h * t), strokeWidth = 1f) }
        series.forEachIndexed { si, s ->
            // Each series on its own range: only the shapes are being claimed to line up.
            val (lo, hi) = ranges[si]
            drawSeries(s, n, lo, hi, palette[si % palette.size])
        }
    }
}
