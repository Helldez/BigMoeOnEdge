package io.bigmoeonedge.app.data

import org.json.JSONObject
import java.util.Locale

/**
 * The Models screen's "For this phone" list: the catalog's entries and the models the server found
 * at its sources, each with the server's check of it here (`POST /api/models/inspect`), ordered and
 * thinned the way the web UI's advisor does (ui/src/lib/machine.ts, the balanced order only). Pure,
 * over the API's shapes: what fits and what is good here is the server's to say, never decided here.
 */

/** A model found at a publisher the server's sources name (`GET /api/discover`), shaped like a catalog entry. */
data class DiscoveredModel(
    val id: String,
    val title: String,
    val quant: String,
    val bytes: Long,
    val blurb: String,
    val publisher: String,
    val repo: String,
    val revision: String,
    /** The shown variant's first file: the name `/api/hf/add` takes until the check picks one. */
    val name: String,
    /** The ids of every variant of the family, the ones a catalog entry may already carry. */
    val variantIds: List<String> = emptyList(),
) {
    companion object {
        fun list(o: JSONObject): List<DiscoveredModel> {
            val a = o.optJSONArray("models") ?: return emptyList()
            return (0 until a.length()).mapNotNull { i ->
                val m = a.optJSONObject(i) ?: return@mapNotNull null
                val id = m.optString("id")
                if (id.isEmpty()) return@mapNotNull null
                val variants = m.optJSONArray("variants")
                DiscoveredModel(
                    id = id,
                    title = m.optString("title", id),
                    quant = m.optString("quant"),
                    bytes = m.optLong("bytes"),
                    blurb = m.optString("blurb"),
                    publisher = m.optString("publisher"),
                    repo = m.optString("repo"),
                    revision = m.optString("revision"),
                    name = m.optString("name"),
                    variantIds = variants?.let { v -> (0 until v.length()).mapNotNull { v.optJSONObject(it)?.optString("id") } }.orEmpty(),
                )
            }
        }
    }
}

/** What the list offers, before any check: an id, a name, a quantization and a size. */
data class AdvisorEntry(val id: String, val title: String, val quant: String, val bytes: Long)

/**
 * The catalog, then what the server found that the catalog does not already list (by the family's id
 * or a variant's): the server drops those too, this holds to it should the two answers cross.
 */
fun discoveredNotInCatalog(catalog: List<CatalogEntry>, found: List<DiscoveredModel>): List<DiscoveredModel> {
    val ids = catalog.map { it.id }.toSet()
    return found.filter { m -> m.id !in ids && m.variantIds.none { it in ids } }
}

fun offeredEntries(catalog: List<CatalogEntry>, found: List<DiscoveredModel>): List<AdvisorEntry> =
    catalog.map { AdvisorEntry(it.id, it.title, it.quant, it.bytes) } +
        discoveredNotInCatalog(catalog, found).map { AdvisorEntry(it.id, it.title, it.quant, it.bytes) }

data class AdvisorRow(
    val id: String,
    val title: String,
    val quant: String,
    val bytes: Long,
    val check: ModelCheck?,
    /** Tokens a second here, priced by the server; null before a measurement or when not priced. */
    val tokS: Double?,
    val params: Long,
    /** ok/warn/err from the server's verdict, "" while unknown. */
    val tone: String,
    /** The server's word: it runs here at a reader's pace or faster (`verdict.good_here`). */
    val good: Boolean,
) {
    /** Bits each weight takes, 0 when the parameter count is not known. */
    val bitsPerWeight: Double get() = if (params > 0) 8.0 * bytes / params else 0.0
}

/** One entry and its check as a row. A discovered family is the variant the server picked here. */
fun advisorRow(e: AdvisorEntry, check: ModelCheck?): AdvisorRow {
    val picked = check?.picked
    return AdvisorRow(
        id = e.id,
        title = if (picked != null) check.title.ifEmpty { e.title } else e.title,
        quant = picked?.quant ?: e.quant.ifEmpty { check?.quant.orEmpty() },
        bytes = picked?.bytes ?: e.bytes,
        check = check,
        tokS = check?.tokS,
        params = check?.nParams ?: 0,
        tone = check?.tone.orEmpty(),
        good = check?.goodHere == true,
    )
}

private fun toneRank(tone: String) = when (tone) {
    "ok" -> 0
    "warn" -> 1
    "err" -> 3
    else -> 2
}

private fun sign(d: Double): Int = if (d > 0) 1 else if (d < 0) -1 else 0

private val byQuality = Comparator<AdvisorRow> { a, b ->
    b.params.compareTo(a.params).takeIf { it != 0 } ?: sign(b.bitsPerWeight - a.bitsPerWeight)
}
private val bySpeed = Comparator<AdvisorRow> { a, b -> sign((b.tokS ?: -1.0) - (a.tokS ?: -1.0)) }

/**
 * The balanced order: what runs here first, then the models the server says are good here (a reader's
 * pace or faster), the largest first, then the rest by speed. Before the phone is measured no speed is
 * known: the smaller first, a quick first run.
 */
fun sortBalanced(rows: List<AdvisorRow>): List<AdvisorRow> = rows.sortedWith { a, b ->
    val t = toneRank(a.tone) - toneRank(b.tone)
    if (t != 0) return@sortedWith t
    val fa = if (a.good) 0 else 1
    val fb = if (b.good) 0 else 1
    if (fa != fb) return@sortedWith fa - fb
    if (a.tokS == null && b.tokS == null) return@sortedWith a.bytes.compareTo(b.bytes)
    if (fa == 0) byQuality.compare(a, b) else bySpeed.compare(a, b).takeIf { it != 0 } ?: byQuality.compare(a, b)
}

/**
 * The rows another row beats on every count, left out of a list of models to choose from: `r` goes
 * when a row that runs here is as fast, as large and as many bits a weight, and more on one of them.
 * Only rows whose speed and size are both known are compared, so nothing is hidden before the phone is
 * measured. A row for a model another row already offers goes too: the one the order puts first stays.
 */
fun hideDominated(all: List<AdvisorRow>): List<AdvisorRow> {
    val kept = all.groupBy { modelKey(it.title) }.values.map { sortBalanced(it).first() }.toSet()
    val rows = all.filter { it in kept }
    fun known(r: AdvisorRow) = r.tokS != null && r.tokS > 0 && r.params > 0
    fun runs(r: AdvisorRow) = r.check?.runsHere == true
    fun beats(s: AdvisorRow, r: AdvisorRow): Boolean {
        val st = s.tokS!!
        val rt = r.tokS!!
        return st >= rt && s.params >= r.params && s.bitsPerWeight >= r.bitsPerWeight &&
            (st > rt || s.params > r.params || s.bitsPerWeight > r.bitsPerWeight)
    }
    return rows.filter { r -> !known(r) || rows.none { s -> s !== r && known(s) && runs(s) && beats(s, r) } }
}

/**
 * The rows a list of models to get shows at first: those good here once the phone is priced, those
 * that run here before (nothing is good before a measurement). A row not checked yet stays, so the list
 * fills in as answers come instead of starting empty. The rest wait behind one button.
 */
fun suitsHere(rows: List<AdvisorRow>): List<AdvisorRow> {
    val priced = rows.any { it.tokS != null }
    return rows.filter { r -> r.check == null || (if (priced) r.good else r.check.runsHere) }
}

// A quantisation tag as llama.cpp and the hubs write them, optionally behind "UD-" or "i1-".
private val QUANT = Regex("[-_.](?:UD-|i1-)?(?:I?Q\\d+(?:_[A-Z0-9]+)*|TQ\\d_\\d|F16|F32|BF16|MXFP\\d|NVFP\\d)$", RegexOption.IGNORE_CASE)
private val SHARD = Regex("-\\d{5}-of-\\d{5}$", RegexOption.IGNORE_CASE)

/** A model as a person names it, from its file: no `.gguf`, no quantisation tag, no shard suffix
 *  (ui/src/lib/modelName.ts). "Qwen3-30B-A3B-Q4_K_M.gguf" is "Qwen3 30B A3B". */
fun modelTitle(file: String): String {
    var s = file.substringAfterLast('/').substringAfterLast('\\')
    if (s.endsWith(".gguf", ignoreCase = true)) s = s.dropLast(5)
    s = s.replace(SHARD, "")
    repeat(2) { if (QUANT.containsMatchIn(s)) s = s.replace(QUANT, "") }
    return s.replace(Regex("[-_]+"), " ").trim().ifEmpty { file }
}

/** A model's name as two entries for it agree on, its quantization off. */
fun modelKey(title: String): String = modelTitle(title).lowercase(Locale.ROOT).replace(Regex("[^a-z0-9.]+"), "")

/** How a model sits on this phone, as a word: from the server's code and figures only (ui/src/lib/modelCheck.ts). */
fun fitWord(c: ModelCheck): String = when {
    c.fit == "no_disk" -> "No room on disk"
    c.fit == "not_a_model" -> "Not a model"
    c.budget <= 0 || c.bytes <= 0 -> "Memory unknown"
    c.fit == "will_not_fit" -> "Too large"
    c.bytes <= c.budget -> "Fits in memory"
    c.fit == "fits" -> "Part from storage"
    else -> "Reads from storage"
}

/** A rate as the web UI writes it (ui/src/lib/plan.ts `rateText`): one decimal, two figures below 0.1. */
fun rateText(tokS: Double): String = when {
    !tokS.isFinite() || tokS <= 0 -> "-"
    tokS >= 0.1 -> String.format(Locale.US, "%.1f", tokS)
    else -> java.math.BigDecimal(tokS).round(java.math.MathContext(2)).toPlainString()
}

/** A speed as the list writes it: "12.3 tok/s". */
fun tokSText(tokS: Double): String = "${rateText(tokS)} tok/s"

/** The row's second line: "Q4_K_M · 4.9 bits · 16.1 GiB", each part only where it is known. */
fun advisorSubline(r: AdvisorRow): String = listOfNotNull(
    r.quant.ifEmpty { null },
    r.bitsPerWeight.takeIf { it > 0 }?.let { String.format(Locale.US, "%.1f bits", it) },
    formatBytes(r.bytes),
).joinToString(" · ")

/** The calibration line, when this phone's answers set the list's price right. */
fun calibratedText(c: ModelCheck): String? {
    val k = c.calibration ?: return null
    val planned = c.plannedTokS ?: return null
    return "Set by this phone's own answers: they ran at ${Math.round(100 * k)}% of the speed this list priced them at, " +
        "so the plan's ${rateText(planned)} tok/s is scaled to match."
}

const val KEPT_TEXT = "From the last time this phone was measured: loading a model measures it again."
