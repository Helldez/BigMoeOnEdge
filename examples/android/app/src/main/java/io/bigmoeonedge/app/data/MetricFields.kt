package io.bigmoeonedge.app.data

import io.bigmoeonedge.app.text.Words

/**
 * What each column of a metrics record means, in the words every UI uses: `metrics.column.<name>`
 * and `metrics.column.<name>.help` in the shared dictionary (ui/src/lib/text/en.ts). The server
 * writes the columns; a column added there and not named in the dictionary still charts, under its
 * own name, which is the right failure.
 */
object MetricColumns {
    /** The columns the server writes, in the order of a record's header. */
    val all: List<String> = listOf(
        "step", "steps", "wall_ms", "io_ms", "compute_ms", "mgmt_ms", "stall_ms", "flash_wait_ms", "read_mib",
        "cache_hit_pct", "cache_budget_mib", "rss_mib", "mem_available_mib", "majflt", "cpu_ms",
        "dense_resident_frac", "mtp_batch", "cpu_temp_c", "turn",
    )

    // words-family: metrics.column.
    private fun word(key: String): String? = Words.t(key).takeIf { it != key }

    /** The column's name in plain words, or null when the dictionary has none. */
    fun label(name: String): String? = word("metrics.column.$name")

    /** One sentence on what the column counts and which way is better, or null. */
    fun help(name: String): String? = word("metrics.column.$name.help")
}

/** One fact of the CSV preamble the app writes from the server's `/api/info`, with what it means. */
data class PreambleFact(val key: String, val label: String, val what: String)

/**
 * The preamble's first line: what the server said about the loaded session (`/api/info`, its
 * `model`), which no parameter holds. These are this app's own file format, so it describes them;
 * every other preamble key is a setting, and the parameter table explains those ([ConfigGlossary]).
 */
object PreambleFacts {
    const val MODEL = "model"
    const val STREAMING = "streaming"
    // What files the app recorded before it wrote its own preamble carry for the same fact.
    const val STREAMING_BEFORE = "moe_stream"

    val all: List<PreambleFact> = listOf(
        PreambleFact("engine", "Engine build", "the engine version that produced these rows. Runs from different builds are not a comparison"),
        PreambleFact(MODEL, "Model", "the gguf, by file name"),
        PreambleFact("arch", "Architecture", "the architecture the gguf declares; which tensors stream is read from their shapes, not from it"),
        PreambleFact("n_ctx", "Context", "the context window the session reserved"),
        PreambleFact("n_expert_used", "Active experts", "experts routed per token, after any override"),
        PreambleFact(STREAMING, "Streamed", "whether experts were streamed from flash; off is the mmap baseline streamed runs are measured against"),
        PreambleFact("compute_threads", "Compute threads", "the threads the compute figures are divided by"),
        PreambleFact("busy_threads", "Busy threads", "every thread busy in a decode, the read lanes included under overlap: the CPU-busy denominator"),
    )

    private val byKey = all.associateBy { it.key }
    fun label(key: String): String? = byKey[key]?.label
}
