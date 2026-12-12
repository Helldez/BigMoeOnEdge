package io.bigmoeonedge.app.ui

import androidx.compose.foundation.layout.*
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import io.bigmoeonedge.app.data.formatBytes
import io.bigmoeonedge.app.engine.PlanPicture
import io.bigmoeonedge.app.engine.PlanResult
import io.bigmoeonedge.app.text.Words
import java.util.Locale

/**
 * The first run's step one, as the web UI's MachineStep: this phone as the planner found it. What a
 * model may hold, the server's sentence about it, and its parts with their pictures, the devices
 * first, then the memory and the storage. Every figure is the plan's; without a plan, only that it
 * is not measured yet. What comes next (the way on) is the caller's.
 */
@Composable
internal fun SetupMachineStep(plan: PlanResult?, threads: Int) {
    val host = plan?.host
    val holdable = host?.holdable ?: 0L
    Text(
        if (holdable > 0) Words.t("setup.machine.title", "size" to formatBytes(holdable)) else Words.t("setup.machine.unknown"),
        style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold,
    )
    host?.text?.takeIf { it.isNotEmpty() }?.let { Text(it, fontSize = 15.sp) }
    Text(Words.t("setup.machine.streams"), fontSize = 14.sp, color = tokens.muted)
    if (plan == null) return
    data class Part(val picture: PlanPicture?, val name: String, val sub: String)
    val devices = plan.devices.sortedBy { it.cpu }.map { d ->
        val sub = if (d.cpu) (if (threads > 0) Words.t("setup.part.threads", "n" to threads) else "") else d.backend
        Part(d.picture, d.description.ifEmpty { d.name }, sub)
    }
    val memory = host?.let {
        Part(it.memoryPicture, Words.t("setup.part.memory"), Words.t("setup.part.memory.sub", "total" to formatBytes(it.memoryTotal), "free" to formatBytes(it.holdable)))
    }
    val storage = host?.let {
        val rate = if (it.storageMibs > 0) Words.t("machine.storage.rate", "rate" to String.format(Locale.US, "%.1f %s", it.storageMibs * 1048576 / 1e9, Words.t("unit.gbPerSec"))) else ""
        Part(it.storagePicture, Words.t("machine.storage"), rate)
    }
    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        (devices + listOfNotNull(memory, storage)).forEach { p ->
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                PartPlate(p.picture, 56.dp)
                Column {
                    Text(p.name, fontWeight = FontWeight.SemiBold, fontSize = 14.sp)
                    if (p.sub.isNotEmpty()) Text(p.sub, style = FigureStyle, color = tokens.muted)
                }
            }
        }
    }
}
