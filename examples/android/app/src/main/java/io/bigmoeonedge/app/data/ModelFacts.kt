package io.bigmoeonedge.app.data

import io.bigmoeonedge.app.text.Words
import org.json.JSONObject

/**
 * A model's characteristics, read from its header: the same list before its download (the Hugging
 * Face check) and after, in the Wizard. The web UI's `ModelFactList.svelte`.
 */
data class ModelFacts(
    val arch: String,
    val isMoe: Boolean,
    val nExpert: Int,
    val nExpertUsed: Int,
    val nLayer: Int,
    val nMoeLayer: Int,
    /** What stays in memory while the experts stream. */
    val residentBytes: Long,
    val expertBytes: Long,
    val tokenCycleBytes: Long,
    val bytes: Long,
    val files: Int = 1,
    /** The experts can stream from the file: only then do the layers and the two sizes say something. */
    val streams: Boolean,
) {
    /** Each fact's name and value, in the order every UI shows them. */
    fun rows(size: (Long) -> String): List<Pair<String, String>> = buildList {
        add(Words.t("hf.fact.arch") to arch.ifEmpty { "?" })
        add(Words.t("hf.fact.experts") to if (isMoe) Words.t("hf.fact.experts.value", "n" to nExpert, "used" to nExpertUsed) else Words.t("hf.fact.dense"))
        if (streams) {
            if (nLayer > 0) add(Words.t("hf.fact.layers") to Words.t("hf.fact.layers.value", "n" to nLayer, "moe" to nMoeLayer))
            add(Words.t("hf.fact.resident") to size(residentBytes))
            add(Words.t("hf.fact.flash") to Words.t("hf.fact.flash.value", "size" to size(expertBytes), "token" to size(tokenCycleBytes)))
        }
        add(Words.t("hf.fact.disk") to if (files > 1) Words.t("hf.fact.disk.files", "size" to size(bytes), "n" to files) else size(bytes))
    }

    companion object {
        /** The plan's `model_facts`; null when it names no file. */
        fun ofPlan(m: JSONObject): ModelFacts? {
            val bytes = m.optLong("file_bytes", 0)
            if (bytes <= 0) return null
            val expert = m.optLong("expert_bytes", 0)
            val moe = m.optBoolean("is_moe", false)
            return ModelFacts(
                arch = m.optString("arch", ""),
                isMoe = moe,
                nExpert = m.optInt("n_expert", 0),
                nExpertUsed = m.optInt("n_expert_used", 0),
                nLayer = m.optInt("n_layer", 0),
                nMoeLayer = m.optInt("n_moe_layer", 0),
                residentBytes = m.optLong("resident_bytes", m.optLong("dense_bytes", 0)),
                expertBytes = expert,
                tokenCycleBytes = m.optLong("token_cycle_bytes", 0),
                bytes = bytes,
                streams = moe && expert > 0,
            )
        }
    }
}
