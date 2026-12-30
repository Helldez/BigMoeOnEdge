package io.bigmoeonedge.app.ui

import android.os.SystemClock
import android.provider.Settings
import androidx.compose.animation.core.EaseInOut
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.Image
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.unit.Dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import io.bigmoeonedge.app.chat.ConversationStatus
import io.bigmoeonedge.app.engine.Engine
import kotlinx.coroutines.delay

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
 * Moe, the mark in a mood ([Mood], docs/design.md "The mascot"), beside the words that say the
 * state; breathing while the engine works. A mood is worn for a moment at least, so a quick one is
 * seen, and Moe blinks between two; an error does not wait. Drawn in the mark's own inks, one
 * drawable for a light ground and one for a dark one.
 */
@Composable
fun StatusLogo(mood: Mood, size: Dp, modifier: Modifier = Modifier) {
    val dark = LocalPalette.current.dark
    val still = reducedMotion()
    var worn by remember { mutableStateOf(mood) }
    var since by remember { mutableLongStateOf(SystemClock.uptimeMillis()) }
    var blinking by remember { mutableStateOf(false) }
    LaunchedEffect(mood, still) {
        blinking = false
        if (mood == worn) return@LaunchedEffect
        if (mood != Mood.ALERT) delay(since + MoodMotion.HoldMs - SystemClock.uptimeMillis())
        worn = mood
        since = SystemClock.uptimeMillis()
        if (still) return@LaunchedEffect
        blinking = true
        delay(MoodMotion.BlinkMs)
        blinking = false
    }
    val face = when {
        blinking -> if (dark) MoodMotion.BlinkInk else MoodMotion.Blink
        else -> if (dark) worn.faceInk else worn.face
    }
    val breath = if (worn.works && !still) breath() else null
    Image(painterResource(face), contentDescription = null, modifier = modifier.size(size).graphicsLayer { alpha = breath?.value ?: 1f })
}

/** The status's words: muted, or warn-coloured when something needs the person. */
@Composable
fun statusColour(mood: Mood): Color = if (mood == Mood.ALERT) tokens.warn else tokens.muted

/** The system's "remove animations": Moe then neither breathes nor blinks. */
@Composable
private fun reducedMotion(): Boolean {
    val context = LocalContext.current
    return remember(context) {
        runCatching { Settings.Global.getFloat(context.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f }.getOrDefault(false)
    }
}

/** Working, Moe breathes: 1 to 0.55 over 1.6 s, there and back. */
@Composable
private fun breath(): State<Float> = rememberInfiniteTransition(label = "breath").animateFloat(
    initialValue = 1f, targetValue = 0.55f,
    animationSpec = infiniteRepeatable(tween(1600, easing = EaseInOut), RepeatMode.Reverse),
    label = "breath",
)
