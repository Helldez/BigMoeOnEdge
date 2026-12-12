package io.bigmoeonedge.app.ui

import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import io.bigmoeonedge.app.engine.ParamSpec
import io.bigmoeonedge.app.engine.paramValueText
import io.bigmoeonedge.app.text.Words

/**
 * The "?" beside a setting or a step (the web UI's HelpButton): what it is, in a dialog the person
 * opens. The page itself carries names and controls only.
 */
@Composable
internal fun HelpButton(title: String, content: @Composable ColumnScope.() -> Unit) {
    var open by remember(title) { mutableStateOf(false) }
    val about = Words.t("param.help.about", "label" to title)
    val quiet = MaterialTheme.colorScheme.onSurfaceVariant
    // 44 dp to touch, the mark half of that.
    Box(
        Modifier.size(44.dp).clip(CircleShape).clickable(role = Role.Button) { open = true }.semantics { contentDescription = about },
        contentAlignment = Alignment.Center,
    ) {
        Box(Modifier.size(22.dp).border(1.dp, quiet, CircleShape), contentAlignment = Alignment.Center) {
            Text("?", fontSize = 13.sp, lineHeight = 13.sp, fontWeight = FontWeight.SemiBold, color = quiet, modifier = Modifier.clearAndSetSemantics {})
        }
    }
    if (open) {
        AlertDialog(
            onDismissRequest = { open = false },
            title = { Text(title) },
            text = { Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(10.dp), content = content) },
            confirmButton = { TextButton(shape = Corner, onClick = { open = false }) { Text(Words.t("action.close")) } },
        )
    }
}

/**
 * What a setting's "?" opens: what it does, what more and less of it do, [why] it holds the value it
 * holds, and what it adds to the command line.
 */
@Composable
internal fun ParamHelp(spec: ParamSpec, flag: String, why: String) {
    HelpButton(spec.label) {
        if (spec.help.isNotEmpty()) Text(spec.help, fontSize = 14.sp)
        spec.effects.forEach { (label, text) ->
            Text(
                buildAnnotatedString {
                    withStyle(SpanStyle(fontWeight = FontWeight.SemiBold)) { append("$label: ") }
                    append(text)
                },
                fontSize = 14.sp,
            )
        }
        if (spec.details.isNotEmpty()) Text(spec.details, fontSize = 14.sp)
        spec.choices.forEach { (v, label) ->
            spec.choiceVerdicts[v]?.second?.takeIf { it.isNotEmpty() }?.let { Text("$label: $it", fontSize = 14.sp, color = warnColor()) }
        }
        if (why.isNotEmpty()) {
            Text(Words.t("param.help.why"), fontWeight = FontWeight.SemiBold, fontSize = 14.sp)
            Text(why, fontSize = 14.sp)
        }
        val command = flag.ifEmpty { spec.flag }
        if (command.isNotEmpty()) {
            Text(Words.t("param.help.command"), fontWeight = FontWeight.SemiBold, fontSize = 14.sp)
            SelectionContainer { Text(command, fontFamily = MonoFont, fontSize = 13.sp) }
            Text("${Words.t("param.default")} ${paramValueText(spec.default).ifEmpty { Words.t("param.none") }}", fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}
