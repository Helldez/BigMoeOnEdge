package io.bigmoeonedge.app.engine

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject

/** One change a run made to the plan's setup: the setting and its value as a person reads it. */
data class RunChange(val key: String, val label: String, val valueText: String)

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
) {
    companion object {
        fun list(o: JSONObject): List<RunEntry> {
            val a = o.optJSONArray("runs") ?: return emptyList()
            return (0 until a.length()).mapNotNull { i ->
                val r = a.optJSONObject(i) ?: return@mapNotNull null
                val c = r.optJSONArray("changed")
                val changed = (0 until (c?.length() ?: 0)).mapNotNull { j ->
                    c!!.optJSONObject(j)?.let { x -> RunChange(x.optString("key"), x.optString("label"), x.optString("value_text")) }
                }
                RunEntry(
                    r.optString("model"), r.optLong("started"), r.optBoolean("auto"), r.optDouble("predicted_tok_s", 0.0),
                    r.optDouble("measured_tok_s", 0.0), changed, r.optString("id"), r.optBoolean("current"), r.optBoolean("loadable"),
                )
            }
        }
    }
}

/** The runs Models and Machine list. */
object Runs {
    suspend fun list(): Result<List<RunEntry>> = withContext(Dispatchers.IO) { catching { RunEntry.list(Engine.api().runs()) } }
}
