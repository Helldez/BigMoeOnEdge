package io.bigmoeonedge.app.ui

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.engine.ConfigState
import io.bigmoeonedge.app.engine.Engine
import io.bigmoeonedge.app.text.Words
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update

/**
 * Every settings change of every screen goes through here, so a screen can say "Saving…" while one
 * is on its way, as the web UI does. The server checks the value: its refusal is the only bounds
 * message a person sees (one rule on the three UIs).
 */
object ConfigSaves {
    private val _pending = MutableStateFlow(0)
    val pending: StateFlow<Int> = _pending.asStateFlow()

    suspend fun save(values: Map<String, Any?>, reset: List<String> = emptyList()): Result<ConfigState> {
        _pending.update { it + 1 }
        try {
            return Engine.setConfig(values, reset)
        } finally {
            _pending.update { it - 1 }
        }
    }
}

/** "Saving…" while a change is on its way to the server, nothing otherwise. */
@Composable
fun SavingNote(modifier: Modifier = Modifier) {
    val pending by ConfigSaves.pending.collectAsStateWithLifecycle()
    if (pending > 0) Text(Words.t("settings.saving"), fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = modifier)
}
