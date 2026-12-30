package io.bigmoeonedge.app.ui

import androidx.compose.foundation.layout.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.chat.Chat
import io.bigmoeonedge.app.text.Words
import io.bigmoeonedge.app.data.AppPrefs
import io.bigmoeonedge.app.data.ModelDownloader
import io.bigmoeonedge.app.data.downloadSummary
import io.bigmoeonedge.app.data.runningTransfers
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.engine.EngineUi
import io.bigmoeonedge.app.engine.contextWarning
import io.bigmoeonedge.app.engine.openAppSettings
import io.bigmoeonedge.app.engine.text
import kotlinx.coroutines.flow.filterIsInstance
import kotlinx.coroutines.launch

/**
 * The status line over every screen (docs/screens.md, "The status line"): what the engine asks a
 * person to know, with the way out when there is one (Models when it has nothing, the app's settings when the
 * system denies it the network), the app's running downloads leading to Models, and, for a loaded
 * model whose context is below what a client of the server sends, while it serves the network, a
 * second line saying so with the setting that raises it (all of it the server's: `model.ctx_advice`),
 * until it is dismissed for that model and context. A model ready is named with Unload, the model in
 * use one tap away from any screen as the web UI's model card has it; one writing an answer the screen
 * shows says nothing. An answer the screen does not show (a network client's, or the open
 * conversation's while another screen is up) is said with Stop, the only way to end it from there.
 * A measurement or a load under way has Stop too ([Engine.stopLoad]), and what Stop ended is said
 * here, not as an error, until it is dismissed or the next one starts. A load that did not open the
 * model (it failed, or the engine stopped while it ran: [ServerInfo.lastLoad], kept by the server
 * across restarts) is said with Dismiss until the next load.
 * `onChat`: the chat screen is the one up, where the composer has the open conversation's Stop.
 */
@Composable
fun EngineStatusLine(onChat: Boolean, onOpenModels: () -> Unit, onOpenSetting: (String) -> Unit) {
    val engine by Engine.state.collectAsStateWithLifecycle()
    val chat by Chat.state.collectAsStateWithLifecycle()
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val info = engine.info
    var live by remember { mutableStateOf<Map<String, ModelDownloader.Progress>>(emptyMap()) }
    LaunchedEffect(Unit) {
        ModelDownloader.events(context).filterIsInstance<ModelDownloader.Event.InFlight>().collect { live = it.downloads }
    }
    val catalog = engine.models?.catalog.orEmpty()
    val downloads = remember(live, catalog) { downloadSummary(runningTransfers(catalog, live) { ModelDownloader.entryProgress(context, it, live) }) }

    val toSettings = Words.t("network.allow") to { openAppSettings(context) }
    val toModels = Words.t("plan.chooseModel") to onOpenModels
    val stop = (if (engine.stopping) Words.t("status.stopping") else Words.t("status.stop")) to { if (!engine.stopping) Engine.stopLoad() }
    // A measurement asked for on Machine, with a model loaded or not: it loads nothing after.
    val measuringOnly = engine.measuring && info?.state != "loading"
    val (text, action) = when {
        !engine.serverUp && engine.networkDenied -> engine.serverError.orEmpty() to toSettings
        !engine.serverUp -> (engine.serverError?.lineSequence()?.firstOrNull()?.take(120) ?: Words.t("buddy.unreachable")) to null
        info == null -> Words.t("buddy.waking") to null
        measuringOnly -> Words.t("status.measuring.long") to stop
        info.state == "planning" -> Words.t("buddy.measuring") to stop
        info.state == "loading" -> Words.t("buddy.loading") to stop
        info.lastLoad != null -> info.lastLoad.text() to (Words.t("action.dismiss") to { Engine.dismissLastLoad() })
        info.state == "error" -> "${Words.t("status.error")}: ${info.error.take(120)}" to toModels.copy(first = Words.t("nav.models"))
        engine.stopped.isNotEmpty() ->
            (if (engine.stopped == EngineUi.STOPPED_MEASURE) Words.t("status.stopped.measure") else Words.t("status.stopped.load")) to (Words.t("action.dismiss") to { Engine.dismissStopped() })
        info.model == null -> Words.t("buddy.noModel") to toModels
        info.generating && !(onChat && (chat.running || chat.sending)) ->
            Words.t("status.generating") to (Words.t("status.stop") to { scope.launch { Engine.cancel() }; Unit })
        info.ready && !info.generating ->
            Words.t("status.loadedModel", "model" to info.model?.label.orEmpty()) to (Words.t("models.unload") to { scope.launch { Engine.unload() }; Unit })
        else -> null to null
    }
    if (text != null || downloads != null) Surface(color = MaterialTheme.colorScheme.surfaceVariant, modifier = Modifier.fillMaxWidth()) {
        Row(Modifier.padding(horizontal = 16.dp, vertical = 2.dp), verticalAlignment = Alignment.CenterVertically) {
            // The denial is the one status a person must read whole to act on: it may wrap.
            Text(text.orEmpty(), fontSize = 12.sp, maxLines = if (engine.networkDenied || engine.stopped.isNotEmpty() || info?.lastLoad != null) 3 else 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f))
            if (downloads != null) {
                TextButton(shape = Corner, onClick = onOpenModels, contentPadding = PaddingValues(horizontal = 8.dp)) { Text(downloads.text, fontSize = 12.sp) }
            }
            if (action != null) TextButton(shape = Corner, onClick = action.second, contentPadding = PaddingValues(horizontal = 8.dp)) { Text(action.first, fontSize = 12.sp) }
        }
    }
    val ctx = contextWarning(info?.model.takeIf { engine.serverUp && info?.ready == true }, engine.params)
    var dismissed by remember { mutableStateOf(AppPrefs.ctxWarningDismissed(context)) }
    if (ctx?.warn == true && ctx.dismissKey != dismissed) {
        Surface(color = tokens.warnTint, modifier = Modifier.fillMaxWidth()) {
            Row(Modifier.padding(horizontal = 16.dp, vertical = 2.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(ctx.text(), fontSize = 12.sp, maxLines = 3, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f))
                TextButton(shape = Corner, onClick = { onOpenSetting(ctx.key) }, contentPadding = PaddingValues(horizontal = 8.dp)) {
                    Text(Words.t("context.raise", "label" to ctx.label), fontSize = 12.sp)
                }
                IconButton(onClick = {
                    AppPrefs.setCtxWarningDismissed(context, ctx.dismissKey)
                    dismissed = ctx.dismissKey
                }) { Icon(Icons.Filled.Close, contentDescription = Words.t("context.dismiss")) }
            }
        }
    }
}
