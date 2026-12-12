package io.bigmoeonedge.app.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.sp
import io.bigmoeonedge.app.data.SafImport
import io.bigmoeonedge.app.text.Words
import kotlinx.coroutines.launch
import java.io.File

/** A gguf picked with the system's file picker and copied where the engine can open it: the one way
 *  in for a file already on the phone, a model or one that goes with a model. */
internal class GgufImport(private val open: () -> Unit) {
    /** The copy under way: how much of it, below 0 while its size is unknown; null with none. */
    var progress by mutableStateOf<Float?>(null)

    fun pick() = open()
}

@Composable
internal fun rememberGgufImport(onFailed: (String) -> Unit, onDone: suspend (File) -> Unit): GgufImport {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var import: GgufImport? by remember { mutableStateOf(null) }
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        import?.progress = -1f
        scope.launch {
            SafImport.importGguf(context, uri) { copied, all -> import?.progress = if (all > 0) (copied.toFloat() / all).coerceIn(0f, 1f) else -1f }
                .onSuccess { import?.progress = null; onDone(it) }
                .onFailure { import?.progress = null; onFailed(it.message ?: "The file could not be imported.") }
        }
    }
    return import ?: GgufImport { picker.launch(arrayOf("*/*")) }.also { import = it }
}

/** The copy's bar, nothing while none runs. */
@Composable
internal fun ImportProgress(import: GgufImport) {
    val f = import.progress ?: return
    Text(Words.t("param.file.copying"), fontSize = 13.sp)
    if (f >= 0f) LinearProgressIndicator(progress = { f }, modifier = Modifier.fillMaxWidth()) else LinearProgressIndicator(Modifier.fillMaxWidth())
}
