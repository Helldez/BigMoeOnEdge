package io.bigmoeonedge.app.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import io.bigmoeonedge.app.data.AdvisorEntry
import io.bigmoeonedge.app.data.AdvisorRow
import io.bigmoeonedge.app.data.CheckState
import io.bigmoeonedge.app.data.KEPT_TEXT
import io.bigmoeonedge.app.data.ModelCheck
import io.bigmoeonedge.app.data.advisorRow
import io.bigmoeonedge.app.data.advisorSubline
import io.bigmoeonedge.app.data.calibratedText
import io.bigmoeonedge.app.data.fitWord
import io.bigmoeonedge.app.data.hideDominated
import io.bigmoeonedge.app.data.modelTitle
import io.bigmoeonedge.app.data.sortBalanced
import io.bigmoeonedge.app.data.suitsHere
import io.bigmoeonedge.app.data.tokSText

/**
 * "For this phone": the catalog and the models the server found, each checked against this phone
 * before any download, in the web UI's balanced order with the rows another beats, and the second
 * entries for one model, left out (data/Advisor.kt). The ones good here show; the rest wait behind
 * one button. A tap opens what the server said of it. Each row has one action, drawn by the screen
 * that owns it ([action]). Nothing here decides what fits: the server does.
 */
@Composable
fun AdvisorSection(
    entries: List<AdvisorEntry>,
    checks: Map<String, CheckState>,
    action: @Composable (id: String, check: ModelCheck?) -> Unit,
) {
    val rows = remember(entries, checks) {
        // A model the server does not offer here is out of the list, not behind "Show more".
        val all = entries.map { advisorRow(it, (checks[it.id] as? CheckState.Done)?.check) }
        sortBalanced(hideDominated(all.filter { it.check?.offered != false }))
    }
    var showAll by rememberSaveable { mutableStateOf(false) }
    val shown = if (showAll) rows else suitsHere(rows)
    val hidden = rows.size - shown.size
    var open by rememberSaveable { mutableStateOf("") }
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Hint("Each model checked against this phone before any download: whether it fits, and how fast it would answer here.")
        if (entries.any { checks[it.id] == null || checks[it.id] == CheckState.Pending }) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                CircularProgressIndicator(Modifier.size(14.dp), strokeWidth = 2.dp)
                Hint("Checking each model against this phone…")
            }
        }
        shown.forEach { r ->
            AdvisorRowView(
                r, checks[r.id], expanded = open == r.id,
                onToggle = { open = if (open == r.id) "" else r.id },
                action = { action(r.id, r.check) },
            )
        }
        if (hidden > 0 || showAll) {
            TextButton(shape = Corner, onClick = { showAll = !showAll }, contentPadding = PaddingValues(horizontal = 0.dp)) {
                Text(if (showAll) "Show only the ones good here" else "Show $hidden more that would be slow or not fit here", fontSize = 13.sp)
            }
        }
    }
}

@Composable
private fun AdvisorRowView(r: AdvisorRow, state: CheckState?, expanded: Boolean, onToggle: () -> Unit, action: @Composable () -> Unit) {
    val c = r.check
    Column(
        Modifier.fillMaxWidth().background(tokens.surface, SheetCorner).border(1.dp, if (expanded) tokens.accent else tokens.line, SheetCorner)
            .clickable(onClick = onToggle).padding(12.dp),
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Text(modelTitle(r.title), fontSize = 14.sp, fontWeight = FontWeight.Medium, maxLines = 2, overflow = TextOverflow.Ellipsis)
                Text(advisorSubline(r), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                when {
                    c != null -> Text(
                        listOfNotNull(fitWord(c), r.tokS?.let(::tokSText) ?: "After a first load").joinToString(" · "),
                        fontSize = 12.sp,
                        color = if (r.tone == "err") MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurface,
                    )
                    state is CheckState.Failed -> Hint("Not checked")
                    else -> Hint("Checking…")
                }
            }
            action()
        }
        if (expanded) {
            HorizontalDivider()
            when {
                c != null -> {
                    Text(c.sentence, fontSize = 13.sp, color = if (r.tone == "err") MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurface)
                    if (c.sizeText.isNotEmpty()) Hint(c.sizeText)
                    if (c.scopeText.isNotEmpty()) Hint(c.scopeText)
                    calibratedText(c)?.let { Hint(it) }
                    if (c.kept) Hint(KEPT_TEXT)
                }
                state is CheckState.Failed -> Hint("Could not be checked now.")
                else -> Hint("Checking…")
            }
        }
    }
}
