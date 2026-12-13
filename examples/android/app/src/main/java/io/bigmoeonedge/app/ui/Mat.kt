package io.bigmoeonedge.app.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.padding
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithCache
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.unit.dp

/**
 * The cutting mat (docs/design.md, "Geometry"): under the machine's parts in the Wizard and under
 * the conversation. Its measures are [MatSpec]'s, shared with every UI, and its colours the
 * palette's ground and line. The lines are laid out once per size, not on every draw.
 */
@Composable
fun Modifier.mat(): Modifier {
    val line = tokens.line
    return background(tokens.bg).drawWithCache {
        val step = MatSpec.Step.dp.toPx()
        val fine = Path()
        val firm = Path()
        val ticks = Path()
        fun at(i: Int) = if (i % MatSpec.FirmEvery == 0) firm to MatSpec.FirmTick.dp.toPx() else fine to MatSpec.FineTick.dp.toPx()
        for (i in 0..(size.width / step).toInt()) {
            val (lines, tick) = at(i)
            lines.line(i * step, 0f, i * step, size.height)
            ticks.line(i * step, 0f, i * step, tick)
        }
        for (i in 0..(size.height / step).toInt()) {
            val (lines, tick) = at(i)
            lines.line(0f, i * step, size.width, i * step)
            ticks.line(0f, i * step, tick, i * step)
        }
        val fineStroke = Stroke(MatSpec.FineWidth.dp.toPx())
        val firmStroke = Stroke(MatSpec.FirmWidth.dp.toPx())
        onDrawBehind {
            drawPath(fine, line, alpha = MatSpec.FineOpacity, style = fineStroke)
            drawPath(firm, line, style = firmStroke)
            drawPath(ticks, line, style = firmStroke)
        }
    }
}

/** Words laid straight on the mat: a wash of the ground, so the lines do not run through them. */
@Composable
fun Modifier.onMat(): Modifier = background(tokens.bg.copy(alpha = MatSpec.Wash)).padding(horizontal = 2.dp)

private fun Path.line(x1: Float, y1: Float, x2: Float, y2: Float) {
    moveTo(x1, y1)
    lineTo(x2, y2)
}
