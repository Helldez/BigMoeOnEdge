package io.bigmoeonedge.app.chat

import org.json.JSONObject

/**
 * How far a round's prompt is read (the server's `prefill` event, docs/server-api.md): `processed`
 * reaches `total - cached`. Live only, until the answer's first piece; drawn as a bar beside the
 * working logo, never as a figure (the web UI's `prefillShare`, one rule on every UI).
 */
data class Prefill(val total: Int, val cached: Int, val processed: Int) {
    /** The share read so far, 0..1; a prompt the context already held is read whole. */
    val share: Float
        get() {
            val todo = total - cached
            return if (todo <= 0) 1f else (processed.toFloat() / todo).coerceIn(0f, 1f)
        }

    val reading get() = share < 1f

    /** A prompt this short is read in a blink: a bar that flashes full says nothing. */
    val worthABar get() = total - cached >= BAR_MIN_TOKENS

    companion object {
        const val BAR_MIN_TOKENS = 256
        /** Past this much reading, the words own up to a long message's wait. */
        const val LONG_READ_MS = 10_000L

        fun of(o: JSONObject): Prefill? =
            if (o.has("total") && o.has("cached") && o.has("processed")) Prefill(o.optInt("total"), o.optInt("cached"), o.optInt("processed")) else null
    }
}
