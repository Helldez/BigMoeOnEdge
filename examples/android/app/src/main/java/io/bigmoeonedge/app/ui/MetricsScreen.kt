package io.bigmoeonedge.app.ui

import androidx.activity.compose.BackHandler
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
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.data.EngineLog
import io.bigmoeonedge.app.data.MetricsRecord
import io.bigmoeonedge.app.data.MetricsRecordStore
import io.bigmoeonedge.app.data.MetricsRecords
import io.bigmoeonedge.app.data.formatBytes
import io.bigmoeonedge.app.data.shareCsv
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.text.Words
import kotlinx.coroutines.launch
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * The live figures, and the per-token records the server writes when recording is on (one CSV per
 * loaded model, the same file on every UI): open one, share one, chart one record's columns against
 * each other, or one column of two records on one axis.
 *
 * The compare view is the point. A claim like "this setting cuts the fault storm" is not settled by
 * a number in a summary: it is settled by seeing the same column from a run with the feature off
 * and a run with it on, on one axis.
 *
 * This file is the screen and its list. The views over a record are in MetricsCharts.kt, the column
 * reference in MetricsGlossary.kt, the live card in MetricsLive.kt; fetching a record is
 * [MetricsRecordStore]'s and parsing it [io.bigmoeonedge.app.data.Csv]'s.
 */
// What the screen is showing. FILE = one record; CORRELATE = one record's own columns;
// COMPARE = two records' same column; GLOSSARY = the column reference.
private enum class View { LIST, FILE, CORRELATE, COMPARE, GLOSSARY }

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun MetricsScreen(modifier: Modifier = Modifier, onBack: (() -> Unit)? = null) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val snackbar = remember { SnackbarHostState() }
    val engine by Engine.state.collectAsStateWithLifecycle()
    var records by remember { mutableStateOf<MetricsRecords?>(null) }
    var listError by remember { mutableStateOf<String?>(null) }
    var refresh by remember { mutableIntStateOf(0) }
    // The records open now, as copies in the cache: one for FILE and CORRELATE, two for COMPARE.
    var opened by remember { mutableStateOf<List<Pair<MetricsRecord, File>>>(emptyList()) }
    var selection by remember { mutableStateOf<List<MetricsRecord>>(emptyList()) }
    var view by remember { mutableStateOf(View.LIST) }
    var busy by remember { mutableStateOf(false) }

    // Again on every finished answer, so a record being written shows its new size.
    LaunchedEffect(refresh, engine.serverUp, engine.turnsDone) {
        if (!engine.serverUp) return@LaunchedEffect
        MetricsRecordStore.list()
            .onSuccess { r -> records = r; listError = null; selection = selection.filter { s -> r.records.any { it.name == s.name } } }
            .onFailure { listError = it.message }
    }

    // A record is read from the server into the cache before any view of it; [then] gets the files.
    fun fetch(rs: List<MetricsRecord>, then: (List<Pair<MetricsRecord, File>>) -> Unit) {
        if (busy) return
        busy = true
        scope.launch {
            val got = rs.map { r -> MetricsRecordStore.file(context, r).map { r to it } }
            busy = false
            val failure = got.firstOrNull { it.isFailure }?.exceptionOrNull()
            if (failure != null) snackbar.showSnackbar(failed(Words.t("metrics.records.openFailed"), failure))
            else then(got.map { it.getOrThrow() })
        }
    }

    // Back steps one level toward the list; the list is the screen's home.
    fun back() {
        when (view) {
            View.CORRELATE -> view = View.FILE
            View.FILE, View.COMPARE, View.GLOSSARY -> view = View.LIST
            View.LIST -> onBack?.invoke()
        }
    }
    // The system back steps the same way, and from the list leaves for wherever the screen was opened from.
    BackHandler(enabled = view != View.LIST || onBack != null) { back() }

    Scaffold(
        modifier = modifier,
        snackbarHost = { SnackbarHost(snackbar) },
        topBar = {
            TopAppBar(
                title = {
                    Text(
                        when (view) {
                            View.COMPARE -> Words.t("metrics.records.compare")
                            View.CORRELATE -> Words.t("metrics.records.correlate")
                            View.GLOSSARY -> Words.t("metrics.meaning")
                            View.FILE -> opened.firstOrNull()?.first?.name ?: Words.t("settings.section.metrics")
                            View.LIST -> Words.t("settings.section.metrics")
                        },
                        maxLines = 1,
                    )
                },
                navigationIcon = {
                    if (view != View.LIST || onBack != null) {
                        IconButton(onClick = { back() }) {
                            Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = Words.t("setup.back"))
                        }
                    } else {
                        Box(Modifier.padding(start = 16.dp)) { BrandMark(wordmark = false) }
                    }
                },
                actions = {
                    if (view == View.FILE) {
                        TextButton(shape = Corner, colors = shellActionColors(), onClick = { view = View.CORRELATE }) { Text(Words.t("metrics.records.correlate.open")) }
                        TextButton(shape = Corner, colors = shellActionColors(), onClick = { shareCsv(context, opened.map { it.second }) }) { Text(Words.t("metrics.records.share")) }
                    }
                    if (view == View.LIST || view == View.FILE || view == View.COMPARE) {
                        TextButton(shape = Corner, colors = shellActionColors(), onClick = { view = View.GLOSSARY }) { Text("?") }
                    }
                },
                colors = shellTopBarColors(),
            )
        },
        bottomBar = {
            if (view == View.LIST && selection.isNotEmpty()) {
                BottomAppBar {
                    Spacer(Modifier.width(12.dp))
                    Text(Words.t("metrics.records.selected", "n" to selection.size), modifier = Modifier.weight(1f), fontSize = 13.sp)
                    TextButton(shape = Corner, enabled = !busy, onClick = { fetch(selection) { got -> shareCsv(context, got.map { it.second }) } }) {
                        Text(Words.t("metrics.records.share"))
                    }
                    TextButton(shape = Corner, enabled = selection.size == 2 && !busy, onClick = {
                        fetch(selection) { got -> opened = got; view = View.COMPARE }
                    }) { Text(Words.t("metrics.records.compare")) }
                    Spacer(Modifier.width(8.dp))
                }
            }
        },
    ) { padding ->
        Column(Modifier.padding(padding)) {
            if (busy) LinearProgressIndicator(Modifier.fillMaxWidth())
            when (view) {
                View.COMPARE -> if (opened.size == 2) CompareView(opened[0].second, opened[1].second, Modifier)
                View.CORRELATE -> opened.firstOrNull()?.let { CorrelateView(it.second, Modifier) }
                View.GLOSSARY -> GlossaryView(Modifier)
                View.FILE -> opened.firstOrNull()?.let { CsvView(it.second, Modifier) }
                View.LIST -> RecordList(
                    records = records,
                    error = listError,
                    selection = selection,
                    onRecording = { on ->
                        scope.launch {
                            MetricsRecordStore.setRecording(on)
                                .onSuccess { now -> records = (records ?: MetricsRecords(now, emptyList())).copy(recording = now); refresh++ }
                                .onFailure { snackbar.showSnackbar(failed(Words.t("settings.saveFailed"), it)) }
                        }
                    },
                    onPick = { r -> fetch(listOf(r)) { got -> opened = got; view = View.FILE } },
                    onToggle = { r ->
                        selection = when {
                            selection.contains(r) -> selection - r
                            selection.size < 2 -> selection + r
                            else -> listOf(selection[1], r) // a third pick replaces the oldest
                        }
                    },
                    onDelete = { r ->
                        scope.launch {
                            MetricsRecordStore.delete(context, r)
                                .onSuccess { selection = selection - r; refresh++ }
                                .onFailure { snackbar.showSnackbar(failed(Words.t("metrics.records.failed"), it)) }
                        }
                    },
                )
            }
        }
    }
}

@Composable
private fun RecordList(
    records: MetricsRecords?,
    error: String?,
    selection: List<MetricsRecord>,
    onRecording: (Boolean) -> Unit,
    onPick: (MetricsRecord) -> Unit,
    onToggle: (MetricsRecord) -> Unit,
    onDelete: (MetricsRecord) -> Unit,
) {
    val stamp = remember { SimpleDateFormat("d MMM HH:mm:ss", Locale.getDefault()) }
    LazyColumn(Modifier.fillMaxSize()) {
        item { LiveCard() }
        item {
            Column(Modifier.padding(horizontal = 16.dp, vertical = 4.dp)) {
                // The server keeps the switch: it records for every UI, and remembers it across starts.
                SwitchRow(Words.t("metrics.records.recording"), Words.t("metrics.records.recording.help"), records?.recording == true) { onRecording(it) }
            }
        }
        if (error != null) item { Text(error, color = MaterialTheme.colorScheme.error, fontSize = 13.sp, modifier = Modifier.padding(16.dp)) }
        val list = records?.records.orEmpty()
        if (records != null && list.isEmpty()) {
            item {
                Column(Modifier.padding(24.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(if (records.recording) Words.t("metrics.records.none.on") else Words.t("metrics.records.none"), fontWeight = FontWeight.Medium)
                }
            }
        }
        if (list.isNotEmpty()) item {
            Text(Words.t("metrics.records.tickTwo"), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.padding(horizontal = 16.dp, vertical = 4.dp))
        }
        items(list, key = { it.name }) { r ->
            ListItem(
                leadingContent = { Checkbox(checked = selection.contains(r), onCheckedChange = { onToggle(r) }) },
                headlineContent = { Text(stamp.format(Date(r.modified * 1000)), fontWeight = FontWeight.Medium, fontSize = 15.sp) },
                supportingContent = {
                    val parts = listOfNotNull(formatBytes(r.bytes), Words.t("metrics.records.current").takeIf { r.current }, r.name)
                    Text(parts.joinToString(", "), fontSize = 11.sp, maxLines = 1)
                },
                // The record being written now is the server's to close first.
                trailingContent = { if (!r.current) TextButton(shape = Corner, onClick = { onDelete(r) }) { Text(Words.t("action.delete")) } },
                modifier = Modifier.clickable(onClick = { onPick(r) }),
            )
            HorizontalDivider()
        }
        item { EngineLogCard() }
    }
}

/**
 * The engine's log: its recent lines as the server keeps them, and Share. Share sends the app's own
 * copy ([EngineLog]), kept in files as the server writes it: the server is a child process that may
 * go down with the phone, and the lines a report needs are the ones from before it did.
 */
@Composable
private fun EngineLogCard() {
    val context = LocalContext.current
    val engine by Engine.state.collectAsStateWithLifecycle()
    var open by remember { mutableStateOf(false) }
    var lines by remember { mutableStateOf<List<String>?>(null) }
    var error by remember { mutableStateOf<String?>(null) }
    LaunchedEffect(open, engine.serverUp, engine.turnsDone) {
        if (!open || !engine.serverUp) return@LaunchedEffect
        MetricsRecordStore.log(LOG_LINES).onSuccess { lines = it; error = null }.onFailure { error = failed(Words.t("log.failed"), it) }
    }
    val files = remember { EngineLog.files(context) }
    Column(Modifier.padding(horizontal = 16.dp, vertical = 12.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text(Words.t("log.title"), fontSize = 15.sp)
                Text(Words.t("log.help"), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            TextButton(shape = Corner, onClick = { open = !open }) { Text(if (open) Words.t("action.hideDetails") else Words.t("action.showDetails")) }
            if (files.isNotEmpty()) TextButton(shape = Corner, onClick = { EngineLog.share(context) }) { Text(Words.t("metrics.records.share")) }
        }
        if (open) {
            error?.let { Text(it, color = MaterialTheme.colorScheme.error, fontSize = 12.sp) }
            Surface(color = MaterialTheme.colorScheme.surfaceVariant, modifier = Modifier.fillMaxWidth().heightIn(max = 360.dp)) {
                Text(
                    lines?.joinToString("\n").orEmpty().ifEmpty { Words.t("log.empty") },
                    fontFamily = MonoFont, fontSize = 10.sp,
                    modifier = Modifier.verticalScroll(rememberScrollState()).horizontalScroll(rememberScrollState()).padding(8.dp),
                )
            }
        }
    }
}

/** The recent lines the log card asks for: enough for a load and an answer, few enough to scroll. */
private const val LOG_LINES = 200
