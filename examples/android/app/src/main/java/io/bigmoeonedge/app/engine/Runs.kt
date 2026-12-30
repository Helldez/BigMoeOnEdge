package io.bigmoeonedge.app.engine

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject

/** One change a run made to the plan's setup: the setting and its value as a person reads it. */
data class RunChange(val key: String, val label: String, val valueText: String)

/** A setting's value in a list, as the web UI's `shortValue`: a long one (a plan's tensor placement) cut short. */
fun shortValue(text: String, max: Int = 120): String = if (text.length > max) text.take(max - 1) + "…" else text

/** One non-default or operator-pinned setting a run used (`GET /api/runs`). */
data class RunSetting(
    val key: String,
    val label: String,
    val valueText: String,
    val defaultText: String = "",
    val source: String = "",
)

/**
 * One run this server made (`GET /api/runs`): the speed it was expected at against the one it wrote at,
 * and what loading it again takes: its [id] ("" from an older server), whether it is the run the loaded
 * model is ([current]) and whether its model's file is still there ([loadable]).
 */
data class RunEntry(
    val model: String,
    val started: Long,
    val auto: Boolean,
    val predictedTokS: Double,
    val measuredTokS: Double,
    val changed: List<RunChange>,
    val id: String = "",
    val current: Boolean = false,
    val loadable: Boolean = false,
    val sentence: String = "",
    val tokens: Int = 0,
    val cacheHitPct: Double = -1.0,
    val nonDefault: List<RunSetting>? = null,
) {
    /** Every setting to show in Details: `non_default` when sent by the server, else `changed` as user-set. */
    val effectiveSettings: List<RunSetting>
        get() = nonDefault ?: changed.map { RunSetting(it.key, it.label, it.valueText, source = "user") }

    companion object {
        fun list(o: JSONObject): List<RunEntry> {
            val a = o.optJSONArray("runs") ?: return emptyList()
            return (0 until a.length()).mapNotNull { i ->
                val r = a.optJSONObject(i) ?: return@mapNotNull null
                val c = r.optJSONArray("changed")
                val changed = (0 until (c?.length() ?: 0)).mapNotNull { j ->
                    c!!.optJSONObject(j)?.let { x -> RunChange(x.optString("key"), x.optString("label"), x.optString("value_text")) }
                }
                val nd = r.optJSONArray("non_default")?.let { arr ->
                    (0 until arr.length()).mapNotNull { j ->
                        arr.optJSONObject(j)?.let { x ->
                            RunSetting(
                                x.optString("key"),
                                x.optString("label"),
                                x.optString("value_text"),
                                x.optString("default_text"),
                                x.optString("source"),
                            )
                        }
                    }
                }
                RunEntry(
                    r.optString("model"), r.optLong("started"), r.optBoolean("auto"), r.optDouble("predicted_tok_s", 0.0),
                    r.optDouble("measured_tok_s", 0.0), changed, r.optString("id"), r.optBoolean("current"), r.optBoolean("loadable"),
                    r.optString("sentence"), r.optInt("tokens", 0), r.optDouble("cache_hit_pct", -1.0), nd,
                )
            }
        }
    }
}

/** The runs Models and Machine list. */
object Runs {
    suspend fun list(): Result<List<RunEntry>> = withContext(Dispatchers.IO) { catching { RunEntry.list(Engine.api().runs()) } }
}
