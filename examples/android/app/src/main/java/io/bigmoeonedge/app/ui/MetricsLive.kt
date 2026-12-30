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
import io.bigmoeonedge.app.data.fmt
import io.bigmoeonedge.app.data.formatMib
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


/**
 * The live card: the current (or last) generation's rate, from the server's token and done events.
 * While it writes, what the token now waits for and finds in memory; once done, where each token's
 * time went in the four terms the desktop UI draws (compute, disk wait, cache management and what
 * nobody claims: zram, preemption, frequency caps) as whole shares that add up to 100, and what the
 * last answer found in memory as a count, the same words as the figures under an answer.
 */
@Composable
internal fun LiveCard() {
    val engine by Engine.state.collectAsStateWithLifecycle()
    val t = engine.live
    val loc = Locale.US
    ElevatedCard(Modifier.fillMaxWidth().padding(12.dp)) {
        Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
            val model = engine.info?.model
            if (model == null) {
                Text(Words.t("metrics.noModel"), fontWeight = FontWeight.Medium)
                return@Column
            }
            if (t.step == 0 && t.avgTokensPerSecond <= 0) {
                Text(Words.t("metrics.empty"), fontWeight = FontWeight.Medium)
                return@Column
            }
            val done = t.avgTokensPerSecond > 0
            Text(
                if (done) String.format(loc, "%.2f tok/s   avg (%d tokens)", t.avgTokensPerSecond, t.step)
                else String.format(loc, "%.2f tok/s   (token %d/%d)", t.tokensPerSecond, t.step, t.steps),
                fontWeight = FontWeight.Bold, fontSize = 18.sp,
            )
            // A model held whole in memory still has its speeds, its time split and its prompt figures:
            // only what a stream measures (the disk and the cache) is left out, and said so.
            val streamed = model.streaming
            if (!streamed) {
                Text(Words.t("metrics.noStreaming"), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            val b = breakdown(t)
            if (b.wallMs > 0.0) {
                Text(String.format(loc, "%.0f ms/token  →  %.2f tok/s", b.wallMs, 1000.0 / b.wallMs), fontWeight = FontWeight.SemiBold, fontSize = 15.sp)
            }
            val last = engine.lastDone?.takeIf { done }
            if (last == null) {
                // While it writes: what the token now waits for, and what it finds in memory.
                if (streamed && b.wallMs > 0) {
                    Text(
                        Words.t("metrics.disk.wait", "pct" to String.format(loc, "%.0f%%", 100.0 * b.flashWaitMs / b.wallMs)),
                        fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                if (t.cacheHitPct >= 0) {
                    Text(String.format(loc, "${Words.t("figure.cache")} %.0f%%", t.cacheHitPct), fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
                    Text(
                        if (t.cacheBudgetMib > 0) Words.t("metrics.cache.budget", "size" to formatMib(t.cacheBudgetMib)) else Words.t("metrics.cache.none"),
                        fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            } else {
                val split = TurnFigures.timeShares(last)
                if (split.isNotEmpty()) {
                    Text(Words.t("metrics.split"), fontWeight = FontWeight.SemiBold, fontSize = 15.sp)
                    val colours = mapOf(
                        "compute" to MaterialTheme.colorScheme.primary, "disk" to MaterialTheme.colorScheme.tertiary,
                        "mgmt" to MaterialTheme.colorScheme.secondary, "other" to MaterialTheme.colorScheme.outline,
                    )
                    val labels = mapOf(
                        "compute" to Words.t("metrics.split.compute"), "disk" to Words.t("metrics.split.disk"),
                        "mgmt" to Words.t("metrics.split.mgmt"), "other" to Words.t("metrics.split.other"),
                    )
                    split.forEach { p -> ShareRow(labels.getValue(p.key), p.pct, colours.getValue(p.key)) }
                }
                val hit = last.optDouble("cache_hit_pct", -1.0)
                if (hit >= 0) Text("${Words.t("figure.cache")}: ${Words.t("figure.cache.value", "n" to Math.round(hit))}", fontSize = 13.sp)
            }
            if (b.cpuBusyPct >= 0.0) {
                val diag = String.format(loc, "CPU %.0f%% busy", b.cpuBusyPct) +
                    if (b.faultsPerToken >= 0.0) String.format(loc, ", %.0f faults/tok", b.faultsPerToken) else ""
                Text(diag, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            engine.cpuTempC?.let { Text(Words.t("metrics.cpuTemp", "temp" to String.format(loc, "%.1f", it)), fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant) }
            if (done) {
                val prefill = if (t.prefillTps > 0) String.format(loc, "prefill %.1f tok/s", t.prefillTps) else ""
                val ttft = if (t.ttftS >= 0) String.format(loc, "TTFT %.2fs", t.ttftS) else ""
                if (prefill.isNotEmpty() || ttft.isNotEmpty()) Text(listOf(prefill, ttft).filter { it.isNotEmpty() }.joinToString(", "), fontSize = 13.sp)
                val read = if (streamed && t.readMib >= 0) String.format(loc, "streamed %.0f MB", t.readMib) else ""
                val cache = if (streamed && t.cacheResidentMib >= 0) String.format(loc, "cache %.0f/%.0f MiB", t.cacheResidentMib, t.cacheBudgetMib) else ""
                if (read.isNotEmpty() || cache.isNotEmpty()) Text(listOf(read, cache).filter { it.isNotEmpty() }.joinToString(", "), fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                // The cache's own account, which a field report could only read from the command line.
                val again = if (streamed && t.cacheBudgetMib > 0 && t.cacheRereadsPerTok >= 0) String.format(loc, "read again %.1f parts per token", t.cacheRereadsPerTok) else ""
                val wait = if (streamed && t.readMib > 0 && t.avgFlashWaitMs >= 0) String.format(loc, "waiting for disk %.0f ms per token", t.avgFlashWaitMs) else ""
                if (again.isNotEmpty() || wait.isNotEmpty()) Text(listOf(again, wait).filter { it.isNotEmpty() }.joinToString(", "), fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                if (t.mtpDecodes > 0 && t.mtpDrafted > 0) {
                    Text(
                        String.format(loc, "guessing: %d/%d kept (%.0f%%), %.2f tok per pass, %.2f tok/s real",
                            t.mtpAccepted, t.mtpDrafted, t.mtpAcceptancePct, t.mtpTokensPerDecode, t.effectiveTokensPerSecond),
                        fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }
        }
    }
}

/** One share of a token's time: its name, a bar, and its whole percentage (the shares add up to 100). */
@Composable
private fun ShareRow(label: String, pct: Int, color: Color) {
    Row(verticalAlignment = androidx.compose.ui.Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(label, fontSize = 12.sp, modifier = Modifier.width(112.dp))
        LinearProgressIndicator(progress = { pct / 100f }, color = color, modifier = Modifier.weight(1f).height(8.dp))
        Text("$pct%", fontSize = 12.sp, modifier = Modifier.width(40.dp))
    }
}
