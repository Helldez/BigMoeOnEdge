package io.bigmoeonedge.app.ui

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
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.engine.RunEntry
import io.bigmoeonedge.app.engine.Runs
import io.bigmoeonedge.app.text.Words
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt

/**
 * The runs this server made, newest first (the web UI's RecentRuns): the model, whether the plan set
 * it up or the person changed something, and the speed it was expected at against the speed it
 * wrote at. Asked again after every finished answer.
 */
@Composable
internal fun RecentRuns() {
    val engine by Engine.state.collectAsStateWithLifecycle()
    var runs by remember { mutableStateOf<List<RunEntry>?>(null) }
    LaunchedEffect(engine.turnsDone, engine.info?.model?.path, engine.serverUp) { runs = Runs.list().getOrDefault(emptyList()) }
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
