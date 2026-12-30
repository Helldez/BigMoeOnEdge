package io.bigmoeonedge.app.ui

import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import io.bigmoeonedge.app.data.tokSText
import io.bigmoeonedge.app.engine.Engine
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.engine.RunEntry
import io.bigmoeonedge.app.engine.Runs
import io.bigmoeonedge.app.engine.shortValue
import io.bigmoeonedge.app.text.Words
import kotlinx.coroutines.launch
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt

/**
 * The runs this server made, newest first (the web UI's RecentRuns): the model, whether the plan set
 * it up or the person changed something, the speed it was expected at against the speed it wrote at,
 * and Load again, which opens the run as it was (its settings and its plan) without measuring
 * anything. Asked again after every finished answer and every change of the engine's state.
 * `onFailure`: says why a load could not start.
 */
@Composable
internal fun RecentRuns(onFailure: (String) -> Unit = {}) {
    val engine by Engine.state.collectAsStateWithLifecycle()
    val scope = rememberCoroutineScope()
    var runs by remember { mutableStateOf<List<RunEntry>?>(null) }
    var asked by remember { mutableStateOf("") }
    var openId by remember { mutableStateOf("") }
    LaunchedEffect(engine.turnsDone, engine.info?.model?.path, engine.info?.state, engine.serverUp) { runs = Runs.list().getOrDefault(emptyList()) }
    val busy = asked.isNotEmpty() || engine.loading
    val list = runs ?: return
    if (list.isEmpty()) {
        Text(Words.t("machine.runs.none"), fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        return
    }
    val stamp = remember { SimpleDateFormat("d MMM HH:mm", Locale.getDefault()) }
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        list.forEachIndexed { i, r ->
            if (i > 0) HorizontalDivider(color = tokens.line)
            val key = r.id.ifEmpty { "${r.started}:$i" }
            val expanded = openId == key
            Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(r.model, Modifier.weight(1f), fontSize = 14.sp, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    StatusBadgeSmall(if (r.auto) Words.t("machine.runs.auto") else Words.t("machine.runs.manual"), if (r.auto) okColor() else MaterialTheme.colorScheme.onSurfaceVariant)
                }
                Text(stamp.format(Date(r.started * 1000)), fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                val expected = if (r.predictedTokS > 0) tokSText(r.predictedTokS) else "-"
                val measured = if (r.measuredTokS > 0) tokSText(r.measuredTokS) else "-"
                val pace = if (r.predictedTokS > 0 && r.measuredTokS > 0) ((r.measuredTokS / r.predictedTokS - 1) * 100).roundToInt() else null
                Text(
                    "${Words.t("machine.runs.expected")} $expected, ${Words.t("machine.runs.measured")} $measured" +
                        (pace?.let { " (${if (it >= 0) "+" else ""}$it%)" } ?: ""),
                    style = FigureStyle, fontSize = 12.sp,
                )
                if (r.changed.isNotEmpty()) Text(r.changed.joinToString(", ") { "${it.label}: ${shortValue(it.valueText)}" }, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                Actions {
                    TextButton(
                        contentPadding = PaddingValues(horizontal = 8.dp),
                        onClick = { openId = if (expanded) "" else key },
                    ) { Text(Words.t(if (expanded) "machine.runs.hideDetails" else "machine.runs.details"), fontSize = 12.sp) }
                    when {
                        r.current -> StatusBadgeSmall(Words.t("machine.runs.current"), okColor())
                        r.id.isNotEmpty() && r.loadable -> OutlinedButton(
                            shape = Corner,
                            enabled = !busy,
                            contentPadding = PaddingValues(horizontal = 12.dp),
                            onClick = {
                                asked = r.id
                                scope.launch {
                                    Engine.loadRun(r.id).onFailure { onFailure(it.message ?: Words.t("machine.runs.loadAgain")) }
                                    asked = ""
                                    runs = Runs.list().getOrDefault(runs.orEmpty())
                                }
                            },
                        ) { Text(if (asked == r.id) Words.t("machine.runs.loading") else Words.t("machine.runs.loadAgain"), fontSize = 13.sp) }
                        r.id.isNotEmpty() -> StatusBadgeSmall(Words.t("machine.runs.gone"), MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
                if (expanded) {
                    val details = r.effectiveSettings
                    Column(Modifier.padding(top = 4.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                        if (r.sentence.isNotEmpty()) Text(r.sentence, fontSize = 12.sp)
                        val meta = buildList {
                            if (r.tokens > 0) add(Words.t("machine.runs.tokens", "n" to r.tokens))
                            if (r.cacheHitPct >= 0) add(Words.t("machine.runs.cacheHit", "pct" to r.cacheHitPct.roundToInt()))
                        }
                        if (meta.isNotEmpty()) Text(meta.joinToString(" · "), fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                        if (details.isEmpty()) {
                            Text(Words.t("machine.runs.allDefault"), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                        } else {
                            // words-family: machine.runs.source.
                            details.forEach { s ->
                                val src = if (s.source.isNotEmpty()) " [${Words.t("machine.runs.source.${s.source}")}]" else ""
                                val def = if (s.defaultText.isNotEmpty()) " (${Words.t("machine.runs.defaultWas", "value" to s.defaultText)})" else ""
                                Text("${s.label}: ${shortValue(s.valueText)}$def$src", style = FigureStyle, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                            }
                        }
                    }
                }
            }
        }
        Text(Words.t("machine.runs.note"), fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

@Composable
private fun StatusBadgeSmall(text: String, colour: Color) {
    Text(text, fontSize = 11.sp, color = colour)
}
