package io.bigmoeonedge.app.ui

import android.provider.Settings
import androidx.compose.animation.core.EaseInOut
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.Image
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.R
import io.bigmoeonedge.app.chat.ConversationStatus
import io.bigmoeonedge.app.chat.ConversationStatus.Mood
import io.bigmoeonedge.app.engine.Engine

/** What the engine is doing, in words ([ConversationStatus]), for an empty conversation's welcome. */
@Composable
fun rememberConversationStatus(): ConversationStatus {
    val engine by Engine.state.collectAsStateWithLifecycle()
    return ConversationStatus.of(
        ConversationStatus.Facts(
            serverUp = engine.serverUp,
            infoKnown = engine.info != null,
            engineState = engine.info?.state.orEmpty(),
        ),
    )
}

/**
 * Moe, the mark in the engine's mood (design/logo.json's moods: idle, busy, alert, sleep, told by
 * the eyes), beside the words that say the state; breathing while it works. Drawn in the mark's own
 * inks, one drawable for a light ground and one for a dark one.
 */
@Composable
fun StatusLogo(mood: Mood, size: Dp, modifier: Modifier = Modifier) {
    val dark = LocalPalette.current.dark
    val face = when (mood) {
        Mood.BUSY -> if (dark) R.drawable.mascot_busy_ink else R.drawable.mascot_busy
        Mood.ALERT -> if (dark) R.drawable.mascot_alert_ink else R.drawable.mascot_alert
        Mood.SLEEP -> if (dark) R.drawable.mascot_sleep_ink else R.drawable.mascot_sleep
        else -> if (dark) R.drawable.mascot_idle_ink else R.drawable.mascot_idle
    }
    Image(painterResource(face), contentDescription = null, modifier = modifier.size(size).alpha(logoAlpha(mood)))
}

/** The mark, breathing: what waits for the first word, as on the web and the iPhone. */
@Composable
fun WaitingLogo(size: Dp, modifier: Modifier = Modifier) {
    Image(painterResource(logoRes), contentDescription = null, modifier = modifier.size(size).alpha(logoAlpha(Mood.BUSY)))
}

/** The status's words: muted, or warn-coloured when something needs the person. */
@Composable
fun statusColour(mood: Mood): Color = if (mood == Mood.ALERT) tokens.warn else tokens.muted

/** Busy, Moe breathes (1 to 0.55 over 1.6 s, there and back); otherwise, and under reduced motion, it is still. */
@Composable
fun logoAlpha(mood: Mood): Float {
    val context = LocalContext.current
    val reduced = remember(context) {
        runCatching { Settings.Global.getFloat(context.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f }.getOrDefault(false)
    }
    if (mood != Mood.BUSY || reduced) return 1f
    val breath by rememberInfiniteTransition(label = "breath").animateFloat(
        initialValue = 1f, targetValue = 0.55f,
        animationSpec = infiniteRepeatable(tween(1600, easing = EaseInOut), RepeatMode.Reverse),
        label = "breath",
    )
    return breath
}
