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


// ── the field reference ─────────────────────────────────────────────────────────────────────────

/** The plotted column in plain words, under a chart or a picker: its label and what it counts. */
@Composable
internal fun FieldNote(name: String) {
    val label = MetricColumns.label(name) ?: return
    Column(verticalArrangement = Arrangement.spacedBy(1.dp)) {
        Text(label, fontSize = 12.sp, fontWeight = FontWeight.Medium)
        MetricColumns.help(name)?.let { Text(it, fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant) }
    }
}

/** A column picker's line: the column's plain name, its CSV name when it has none. */
internal fun columnLabel(name: String): String = MetricColumns.label(name) ?: name

@Composable
internal fun GlossaryView(modifier: Modifier) {
    val glossary = rememberGlossary()
    LazyColumn(modifier.fillMaxSize().padding(horizontal = 12.dp)) {
        // Two halves, in the order a file is read: the preamble says what the run was configured
        // with, the columns say what it then measured.
        item { GlossarySection(Words.t("metrics.records.columns"), null, top = 10.dp) }
        items(MetricColumns.all) { name ->
            GlossaryEntry(name, columnLabel(name), MetricColumns.help(name).orEmpty())
        }
        // The configuration half: a run's whole preamble (#136) is only half an answer while the
        // settings it names go unexplained.
        item { GlossarySection(Words.t("metrics.records.config"), Words.t("metrics.records.config.help"), top = 24.dp) }
        items(PreambleFacts.all) { f ->
            GlossaryEntry(f.key, f.label, f.what)
        }
        // Every setting, from the parameter table: its label and help are the engine's own words,
        // so a reader who follows a setting into Settings or the code finds the same sentence.
        if (glossary.params.isEmpty()) {
            item {
                Text(Words.t("metrics.records.config.waiting"), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        items(glossary.params) { p ->
            GlossaryEntry(ConfigGlossary.preambleKey(p.key), p.label + if (p.lossy) " (${Words.t("param.lossy")})" else "", p.help)
        }
    }
}

@Composable
private fun GlossaryEntry(key: String, label: String, what: String) {
    Column(Modifier.padding(vertical = 8.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
        Text(key, fontFamily = MonoFont, fontSize = 13.sp, fontWeight = FontWeight.Bold)
        Text(label, fontSize = 12.sp, fontWeight = FontWeight.Medium)
        if (what.isNotEmpty()) Text(what, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
    HorizontalDivider()
}

/** A glossary section heading and its one-paragraph framing, so both halves are introduced alike. */
@Composable
private fun GlossarySection(title: String, blurb: String?, top: androidx.compose.ui.unit.Dp) {
    Column(Modifier.padding(top = top, bottom = 10.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(title, fontSize = 15.sp, fontWeight = FontWeight.Bold)
        if (blurb != null) Text(blurb, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}
