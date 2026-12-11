package io.bigmoeonedge.app.engine

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject

/** One setting the rules took again to fit a tried change: its label, and its value before and after. */
data class MovedSetting(val knob: String, val label: String, val before: String, val after: String)

/**
 * What a tried value does against the plan it is tried on, in the server's words (`effects` of
 * `POST /api/plan/try`): [code] is speed, memory, quality or moved; [tone] ok, warn or err only
 * picks a colour; speed carries the rates [before] and [after].
 */
data class PlanEffect(
    val code: String,
    val tone: String,
    val text: String,
    val before: Double = 0.0,
    val after: Double = 0.0,
    val moved: List<MovedSetting> = emptyList(),
) {
    companion object {
        fun list(o: JSONObject): List<PlanEffect> {
            val a = o.optJSONArray("effects") ?: return emptyList()
            return (0 until a.length()).mapNotNull { i ->
                val e = a.optJSONObject(i) ?: return@mapNotNull null
                val m = e.optJSONArray("moved")
                val moved = (0 until (m?.length() ?: 0)).mapNotNull { j ->
                    m!!.optJSONObject(j)?.let { x -> MovedSetting(x.optString("knob"), x.optString("label"), x.optString("before"), x.optString("after")) }
                }
                PlanEffect(e.optString("code"), e.optString("tone"), e.optString("text"), e.optDouble("before", 0.0), e.optDouble("after", 0.0), moved)
            }
        }
    }
}

/** The plan a tried value makes: its sentence and what changes against the plan it was tried on. */
data class PlanTry(val sentence: String, val effects: List<PlanEffect>) {
    companion object {
        fun of(o: JSONObject) = PlanTry(o.optJSONObject("summary")?.optString("sentence").orEmpty().ifEmpty { o.optString("sentence") }, PlanEffect.list(o))
    }
}

/** One change a run made to the plan's setup: the setting and its value as a person reads it. */
data class RunChange(val key: String, val label: String, val valueText: String)

/** One run this server made (`GET /api/runs`): the speed it was expected at against the one it wrote at. */
data class RunEntry(
    val model: String,
    val started: Long,
    val auto: Boolean,
    val predictedTokS: Double,
    val measuredTokS: Double,
    val changed: List<RunChange>,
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
                RunEntry(r.optString("model"), r.optLong("started"), r.optBoolean("auto"), r.optDouble("predicted_tok_s", 0.0), r.optDouble("measured_tok_s", 0.0), changed)
            }
        }
    }
}

/** The planner's answers a Machine screen asks for beside the plan itself. */
object PlanQuestions {
    /** [key] tried at [value] (null: back to the plan), priced on the facts the last plan measured. */
    suspend fun tryValue(key: String, value: Any?): Result<PlanTry> = withContext(Dispatchers.IO) {
        catching { PlanTry.of(Engine.api().tryPlan(JSONObject().put(key, value ?: JSONObject.NULL))) }
    }

    suspend fun runs(): Result<List<RunEntry>> = withContext(Dispatchers.IO) { catching { RunEntry.list(Engine.api().runs()) } }
}
