package io.bigmoeonedge.app.chat

import io.bigmoeonedge.app.text.Words
import org.json.JSONObject
import java.util.Locale
import kotlin.math.roundToLong

/** One figure of a finished answer: what it is, its value, and what it measures in plain words. */
data class TurnFigure(val id: String, val label: String, val value: String, val hint: String)

/** One part of a token's time: [key] is compute, disk, mgmt or other; [pct] a whole percentage. */
data class TimeShare(val key: String, val pct: Int)

/** A finished answer's run summary (the engine's `done` event) and the context the model had then. */
data class TurnSummary(val summary: JSONObject, val nCtx: Int)

/**
 * The figures of a finished answer, from the turn's own summary, in the words every other screen uses
 * for the same quantity; the one quiet line under the answer (`tg … · pp …`) and the list it opens to.
 * The same rules as the web UI (ui/src/lib/turnMetrics.ts, ui/src/components/chat/TurnFigures.svelte).
 */
object TurnFigures {
    private val US = Locale.US

    /** A value longer than this goes on its own line under its label; a shorter one sits at the label's right. */
    const val INLINE_VALUE_MAX = 24

    private fun f1(v: Double) = String.format(US, "%.1f", v)

    /** The prompt-reading rate: the engine's, or the tokens read over the time it took; 0 when unknown. */
    fun prefillRate(s: JSONObject): Double {
        val tps = s.optDouble("prefill_tps", 0.0)
        if (tps > 0) return tps
        val n = s.optInt("n_prompt", -1)
        val secs = s.optDouble("prefill_s", 0.0)
        return if (n > 0 && secs > 0) n / secs else 0.0
    }

    /** The one line under a finished answer: the writing speed, then the reading speed when known. */
    fun line(s: JSONObject): String {
        val tg = live(s.optDouble("tok_s", 0.0))
        val pp = prefillRate(s)
        return if (pp > 0) "$tg, pp ${String.format(US, "%.0f", pp)} tok/s" else tg
    }

    /**
     * The live writing speed so far: smoothed tokens over smoothed time, as the web UI's, so passes that
     * confirm different numbers of tokens weigh by the time they took. [step] is the pass's first token.
     */
    data class LiveSpeed(val step: Int = 0, val tokens: Double = 0.0, val wallMs: Double = 0.0) {
        val tokS: Double get() = if (wallMs > 0) 1000 * tokens / wallMs else 0.0

        /** One timed pass more; a pass begun again at an earlier token is a new answer. */
        fun next(step: Int, batch: Int, passMs: Double): LiveSpeed =
            if (wallMs <= 0 || step < this.step) LiveSpeed(step, batch.toDouble(), passMs)
            else LiveSpeed(step, ema(tokens, batch.toDouble()), ema(wallMs, passMs))
    }

    /** Exponential smoothing, [alpha] 0.2 as the web UI's: [prev] null starts from the sample. */
    fun ema(prev: Double?, sample: Double, alpha: Double = 0.2): Double =
        if (prev == null || !prev.isFinite()) sample else prev + alpha * (sample - prev)

    /** The writing speed while an answer streams, where the finished line will land. */
    fun live(tokS: Double): String = "tg ${f1(tokS)} tok/s"

    /**
     * Where each token's time went, as whole percentages that add up to exactly 100 (largest
     * remainder): computing, waiting for the disk, managing the cache, and what no measured term
     * claims. Parts that round to nothing are left out. Empty when the turn has no rate.
     */
    fun timeShares(s: JSONObject): List<TimeShare> {
        val tokS = s.optDouble("tok_s", 0.0)
        if (!(tokS > 0)) return emptyList()
        val wall = 1 / tokS
        val compute = maxOf(0.0, s.optDouble("compute_s_tok", 0.0))
        val disk = maxOf(0.0, s.optDouble("flash_wait_s_tok", 0.0))
        val mgmt = maxOf(0.0, s.optDouble("mgmt_s_tok", 0.0))
        val other = maxOf(0.0, wall - compute - disk - mgmt)
        val parts = listOf("compute" to compute, "disk" to disk, "mgmt" to mgmt, "other" to other)
        return largestRemainder(parts.map { it.second }).let { pct ->
            parts.mapIndexed { i, (key, _) -> TimeShare(key, pct[i]) }.filter { it.pct > 0 }
        }
    }

    /**
     * [values] as whole percentages of their sum that add up to exactly 100: each rounded down, the
     * points left over handed to the largest remainders, a tie to the earlier part (the sort is
     * stable). All zeros when the sum is not positive. ui/src/lib/parity.json holds the shared cases.
     */
    fun largestRemainder(values: List<Double>): List<Int> {
        val total = values.sum()
        if (!(total > 0)) return values.map { 0 }
        val exact = values.map { 100 * it / total }
        val pct = exact.map { Math.floor(it).toInt() }.toMutableList()
        var left = 100 - pct.sum()
        for (i in exact.indices.sortedByDescending { exact[it] - Math.floor(exact[it]) }) {
            if (left <= 0) break
            pct[i]++
            left--
        }
        return pct
    }

    // words-family: figure.time.
    private fun shareText(p: TimeShare) = Words.t("figure.time.${if (p.key in TIME_KEYS) p.key else "other"}", "pct" to p.pct)

    private val TIME_KEYS = setOf("compute", "disk", "mgmt")

    /**
     * Every figure of the answer, [expectedTokS] being the rate the plan predicts (null when none).
     * Only the time split is a set of percentages, and it adds up to 100; what was found in memory is
     * a different quantity, so it is said as a count, never as a percentage beside the time shares.
     */
    fun of(s: JSONObject, nCtx: Int, expectedTokS: Double?): List<TurnFigure> {
        val out = mutableListOf<TurnFigure>()
        val tokS = s.optDouble("tok_s", 0.0)
        val expected = if (expectedTokS != null && expectedTokS > 0) Words.t("figure.speed.expected", "rate" to f1(expectedTokS)) else ""
        out += TurnFigure("speed", Words.t("figure.speed"), Words.t("figure.rate", "rate" to f1(tokS)) + expected, Words.t("figure.speed.hint"))
        val shares = timeShares(s)
        if (shares.isNotEmpty()) out += TurnFigure("time", Words.t("figure.time"), shares.joinToString(", ", transform = ::shareText), Words.t("figure.time.hint"))
        val hit = s.optDouble("cache_hit_pct", -1.0)
        if (hit >= 0) out += TurnFigure("cache", Words.t("figure.cache"), Words.t("figure.cache.value", "n" to hit.roundToLong()), Words.t("figure.cache.hint"))
        val prefillS = s.optDouble("prefill_s", 0.0)
        if (prefillS > 0) {
            // The tokens this turn read: with the conversation's leading tokens reused from the KV
            // cache, that is the new message, not the whole history.
            val n = maxOf(0, s.optInt("n_prompt", 0))
            out += TurnFigure("prompt", Words.t("figure.prompt"), Words.t("figure.prompt.value", "rate" to f1(prefillRate(s)), "n" to n, "s" to f1(prefillS)), Words.t("figure.prompt.hint"))
        }
        val nPast = s.optInt("n_past", -1)
        if (nPast >= 0 && nCtx > 0) {
            out += TurnFigure("context", Words.t("figure.context"), Words.t("figure.context.value", "used" to String.format(US, "%,d", nPast), "total" to String.format(US, "%,d", nCtx)), Words.t("figure.context.hint"))
        }
        val drafted = s.optLong("mtp_drafted", 0)
        if (s.optLong("mtp_decodes", 0) > 0 && drafted > 0) {
            out += TurnFigure("drafts", Words.t("figure.drafts"), Words.t("figure.drafts.value", "kept" to s.optLong("mtp_accepted", 0), "drafted" to drafted), Words.t("figure.drafts.hint"))
        }
        if (s.optBoolean("cancelled", false)) out += TurnFigure("stopped", Words.t("figure.stopped"), "", Words.t("figure.stopped.hint"))
        return out
    }
}
