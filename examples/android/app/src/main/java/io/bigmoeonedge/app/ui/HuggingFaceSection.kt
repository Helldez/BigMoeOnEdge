package io.bigmoeonedge.app.ui

import androidx.compose.foundation.border
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.toggleable
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import io.bigmoeonedge.app.data.FileRole
import io.bigmoeonedge.app.data.HF_STEPS
import io.bigmoeonedge.app.data.HfFacts
import io.bigmoeonedge.app.data.fitTone
import io.bigmoeonedge.app.data.hfStep
import io.bigmoeonedge.app.data.HfModel
import io.bigmoeonedge.app.data.HfRepoHit
import io.bigmoeonedge.app.engine.ApiException
import io.bigmoeonedge.app.data.formatBytes
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.text.Words
import kotlinx.coroutines.launch

/**
 * A model from a Hugging Face repository, as four steps a person follows (docs/screens.md, "Models"):
 * Find (a name searched, or a repository listed), Pick (one of its models), Check (the server reads
 * its header against this phone), Download (it becomes a catalog entry and [onAdded] starts its
 * download the way every entry is downloaded here; a refusal it throws shows on the card). The
 * verdict's headline and its colour are the server's (`verdict.headline`, `verdict.fit`); the app
 * reads no gguf and keeps no threshold.
 */
@Composable
fun HuggingFaceSection(onAdded: suspend (id: String) -> Unit) {
    val scope = rememberCoroutineScope()
    var repo by rememberSaveable { mutableStateOf("") }
    var token by rememberSaveable { mutableStateOf("") }
    var askToken by rememberSaveable { mutableStateOf(false) }
    var listed by remember { mutableStateOf("") }
    var models by remember { mutableStateOf<List<HfModel>?>(null) }
    var hits by remember { mutableStateOf<List<HfRepoHit>?>(null) } // a search's repositories, when the text was not one
    var selected by remember { mutableStateOf("") }
    var facts by remember { mutableStateOf<HfFacts?>(null) }
    // The model's projector, where the repository has one: downloaded with it unless the person says not.
    var projector by remember { mutableStateOf(true) }
    var busy by remember { mutableStateOf("") }
    var error by remember { mutableStateOf("") }
    var added by remember { mutableStateOf("") }
    var companionsOpen by remember { mutableStateOf(false) }

    val chosen = models?.firstOrNull { it.name == selected }

    fun run(what: String, block: suspend () -> Unit) {
        scope.launch {
            busy = what
            error = ""
            try {
                block()
            } catch (e: Exception) {
                error = e.message ?: e.toString()
            } finally {
                busy = ""
            }
        }
    }

    // `target` is what to list: the field's text on Find, a result's id when one is opened. Opening a
    // result keeps the search's results and the field's text, so Back returns to them as they were.
    fun list(target: String = repo, fromResults: Boolean = false) = run("list") {
        facts = null
        added = ""
        if (!fromResults) hits = null
        val r = Engine.hfModels(target, token).getOrElse { e ->
            // Not a repository: a name to search for, and the repositories found are offered instead.
            if (e !is ApiException || e.code != ApiException.CODE_NOT_A_REPO) throw e
            models = null
            hits = Engine.hfSearch(target, token).getOrThrow().repos
            return@run
        }
        models = r.models
        listed = r.repo
        // A URL that named a file preselects it; a repository with one model needs no choice.
        selected = when {
            r.file.isNotEmpty() && r.models.any { it.name == r.file } -> r.file
            r.models.size == 1 -> r.models[0].name
            else -> ""
        }
    }

    // From a repository opened out of the results, back to the results.
    fun back() {
        models = null
        listed = ""
        selected = ""
        facts = null
        added = ""
    }

    fun inspect() = run("inspect") { facts = Engine.hfInspect(listed, selected, token, projector).getOrThrow() }

    fun add() = run("add") {
        val id = Engine.hfAdd(listed, selected, token, projector).getOrThrow()
        // "Downloading" only once the download has started: a refusal (a full disk) throws out of
        // onAdded and shows here instead.
        onAdded(id)
        added = id
    }

    val step = hfStep(listed = models != null || hits != null, chosen = chosen != null, checked = facts != null, added = added.isNotEmpty())
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        // Titled by the screen that places it ("Search any model on Hugging Face", first on Models).
        Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            HF_STEPS.forEachIndexed { i, label ->
                val colour = when {
                    i == step -> MaterialTheme.colorScheme.primary
                    i < step -> MaterialTheme.colorScheme.onSurface
                    else -> MaterialTheme.colorScheme.onSurfaceVariant
                }
                Text(
                    "${i + 1} $label", fontSize = 12.sp, color = colour,
                    fontWeight = if (i == step) FontWeight.Bold else FontWeight.Normal,
                    modifier = Modifier.border(if (i == step) 2.dp else 1.dp, colour).padding(horizontal = 6.dp, vertical = 2.dp),
                )
            }
        }
        Text(
            "A model's name to search for, or a repository. The server lists the repository's gguf files, reads the header of the one you pick before any download, and says whether it fits here.",
            fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        // The keyboard's own key finds, as the button does and on the same terms; the keyboard then
        // goes, so the results it would cover are in view.
        val canList = repo.isNotBlank() && busy.isEmpty()
        val focus = LocalFocusManager.current
        val find = KeyboardActions(onSearch = { if (canList) { focus.clearFocus(); list() } })
        OutlinedTextField(
            value = repo, onValueChange = { repo = it },
            label = { Text("Search, or owner/name, or a huggingface.co link") },
            singleLine = true, modifier = Modifier.fillMaxWidth(),
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search), keyboardActions = find,
        )
        Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Button(
                colors = primaryButtonColors(),
                shape = Corner, onClick = { list() },
                enabled = canList, modifier = Modifier.weight(1f),
            ) { Text(if (busy == "list") "Looking…" else "Find") }
            OutlinedButton(shape = Corner, onClick = { askToken = !askToken }, modifier = Modifier.weight(1f)) {
                Text(if (askToken) "Hide token" else "Token")
            }
        }
        if (askToken) {
            OutlinedTextField(
                value = token, onValueChange = { token = it },
                label = { Text("Access token, for a gated or private repository") },
                supportingText = { Text("Used for these requests and kept nowhere.", fontSize = 11.sp) },
                singleLine = true, visualTransformation = PasswordVisualTransformation(), modifier = Modifier.fillMaxWidth(),
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search), keyboardActions = find,
            )
        }
        if (error.isNotEmpty()) Text(error, fontSize = 12.sp, color = MaterialTheme.colorScheme.error)

        hits?.takeIf { models == null }?.let { found ->
            if (found.isEmpty()) {
                Text("No repository with gguf files matches \"$repo\".", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            } else {
                found.forEach { h ->
                    Column(
                        Modifier
                            .fillMaxWidth()
                            .selectable(selected = false, onClick = { list(h.id, fromResults = true) })
                            .padding(vertical = 4.dp),
                    ) {
                        Text(h.id, fontSize = 13.sp, color = MaterialTheme.colorScheme.primary, maxLines = 2, overflow = TextOverflow.Ellipsis)
                        Text(
                            listOfNotNull(
                                "${h.downloads} downloads", "${h.likes} likes",
                                FileRole.isoDate(h.modified).takeIf { it.isNotEmpty() }?.let { "updated $it" },
                                if (h.gated) "gated: needs a token" else null,
                            ).joinToString(", "),
                            fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
            }
        }

        models?.let { list ->
            if (hits != null) {
                // The repository on a line of its own and the button under it: side by side, a long
                // id wrapped into the button's height and ran under it on a phone.
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(listed, fontSize = 12.sp, maxLines = 2, overflow = TextOverflow.Ellipsis)
                    OutlinedButton(shape = Corner, onClick = { back() }) { Text("Back to the results") }
                }
            }
            if (list.isEmpty()) {
                Text("No gguf files in $listed.", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            } else {
                // Files whose names suggest a projector or a draft head go after the models, folded:
                // the name is only a hint, so they can still be checked, and the header then decides.
                val (main, companions) = FileRole.split(list) { it.role }
                @Composable
                fun ModelChoice(m: HfModel) {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        modifier = Modifier
                            .fillMaxWidth()
                            .selectable(selected = m.name == selected, onClick = { selected = m.name; projector = true; facts = null; added = "" }),
                    ) {
                        RadioButton(selected = m.name == selected, onClick = null)
                        Column(Modifier.weight(1f)) {
                            Text(m.name, fontSize = 13.sp, maxLines = 2, overflow = TextOverflow.Ellipsis)
                            Text(
                                listOfNotNull(
                                    m.quant.takeIf { it.isNotEmpty() },
                                    "~${formatBytes(m.bytes)}",
                                    if (m.count > 1) "${m.count} shards" else null,
                                    if (!m.complete) "incomplete" else null,
                                ).joinToString(", "),
                                fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                    }
                }
                main.forEach { ModelChoice(it) }
                if (companions.isNotEmpty()) {
                    TextButton(shape = Corner, onClick = { companionsOpen = !companionsOpen }, contentPadding = PaddingValues(horizontal = 0.dp)) {
                        Text(
                            Words.tp("hf.companions", companions.size) +
                                if (companionsOpen) "" else ", show",
                            fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                    if (companionsOpen) companions.forEach { ModelChoice(it) }
                }
                Button(
                    colors = primaryButtonColors(),
                    shape = Corner, onClick = { inspect() },
                    enabled = chosen != null && busy.isEmpty(), modifier = Modifier.fillMaxWidth(),
                ) { Text(if (busy == "inspect") "Reading the header…" else "Check it fits here") }
                if (chosen == null) Hint("Pick a model above first.")
            }
        }

        facts?.let { f ->
            if (chosen == null) return@let
            HorizontalDivider()
            // The verdict as a headline: the server's line, coloured by its code; no threshold here.
            val tone = toneColor(fitTone(f.fit, f.mode))
            Text(f.headline.ifEmpty { f.mode }, fontSize = 15.sp, fontWeight = FontWeight.Bold, color = tone)
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(f.name, fontSize = 13.sp, fontWeight = FontWeight.Medium, maxLines = 2, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f))
                Chip(f.mode, tone)
            }
            if (f.readable) {
                val lines = buildList {
                    add("Architecture: ${f.arch.ifEmpty { "?" }}")
                    if (FileRole.isCompanion(f.role)) add("What it is: ${FileRole.label(f.role)}")
                    add(if (f.isMoe) "Experts: ${f.nExpert}, ${f.nExpertUsed} per token" else "Experts: none (dense)")
                    if (f.streamable) {
                        add("Layers: ${f.nLayer} (${f.nMoeLayer} with experts)")
                        add("Resident: ~${formatBytes(f.denseBytes)}")
                        add("Experts on flash: ~${formatBytes(f.expertBytes)}, ~${f.tokenCycleBytes shr 20} MiB a token")
                    }
                    add("On disk: ~${formatBytes(f.bytes)}" + if (f.files > 1) " in ${f.files} files" else "")
                }
                lines.forEach { Text(it, fontSize = 12.sp) }
            }
            Text(f.memory, fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            Text(f.disk, fontSize = 12.sp, color = if (f.downloadable) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.error)
            if (chosen.projectorBytes > 0 && added.isEmpty()) {
                // Checked again on a change: what the disk must hold is the server's to say.
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    modifier = Modifier.fillMaxWidth().toggleable(value = projector, enabled = busy.isEmpty(), role = Role.Checkbox) { projector = it; inspect() },
                ) {
                    Checkbox(checked = projector, onCheckedChange = null, enabled = busy.isEmpty())
                    Text(Words.t("hf.projector", "size" to formatBytes(chosen.projectorBytes)), fontSize = 13.sp, modifier = Modifier.weight(1f))
                }
            }
            if (added.isNotEmpty()) {
                Text("Downloading: follow it in Your models; Load appears on its row when it is done.", fontSize = 12.sp, color = MaterialTheme.colorScheme.primary)
            } else {
                Button(
                    colors = primaryButtonColors(),
                    shape = Corner, onClick = { add() },
                    enabled = f.downloadable && chosen.complete && busy.isEmpty(), modifier = Modifier.fillMaxWidth(),
                ) { Text(if (busy == "add") "Starting…" else "Download") }
                if (!chosen.complete) Hint("Shards are missing from the repository: it cannot be downloaded whole.")
            }
        }
    }
}
