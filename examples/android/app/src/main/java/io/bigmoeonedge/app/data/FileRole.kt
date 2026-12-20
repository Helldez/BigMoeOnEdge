package io.bigmoeonedge.app.data

import io.bigmoeonedge.app.text.Words

/**
 * What a gguf file is for, as the server reports it (`role`, docs/server-api.md, "Models"): a model
 * to chat with, or a companion file that only goes with one. The server decides, from the header on
 * this phone and on inspect, from the name in a repository listing; this only names the answer and
 * keeps the companions apart so they do not read as models. The web UI does the same (ui/src/lib/roles.ts).
 */
object FileRole {
    /** True for a file the server says is not a model to load. "" (an unreadable header) is not known to be one. */
    fun isCompanion(role: String): Boolean = role.isNotEmpty() && role != "model"

    fun label(role: String): String = when (role) {
        "projector" -> Words.t("role.projector")
        "draft" -> Words.t("role.draft")
        "adapter" -> Words.t("role.adapter")
        "model" -> Words.t("role.model")
        else -> Words.t("role.other")
    }

    /** How many of the models a companion goes with are named; the rest are counted. */
    private const val NAMED = 2

    /** The first models named in [one], the rest counted in [more]. words-family: models.companion. */
    private fun naming(models: List<String>, one: String, more: String): String {
        val names = models.take(NAMED).joinToString(", ")
        val n = models.size - NAMED
        return if (n > 0) Words.t(more, "names" to names, "n" to n) else Words.t(one, "names" to names)
    }

    /**
     * Which of the models listed a companion file goes with, in words; "" where the server does not say.
     * One it goes with by none of them but [fits] (a projector no load takes by itself) says so, and
     * where a person chooses it.
     */
    fun goesWith(models: List<String>?, fits: List<String>? = null): String {
        if (models == null) return ""
        if (models.isNotEmpty()) return naming(models, "models.companion.for", "models.companion.forMore")
        if (!fits.isNullOrEmpty()) return naming(fits, "models.companion.fits", "models.companion.fitsMore")
        return Words.t("models.companion.forNone")
    }

    /** The models first, the companion files after them, each in the order given. */
    fun <T> split(items: List<T>, role: (T) -> String): Pair<List<T>, List<T>> = items.partition { !isCompanion(role(it)) }

    /** The date part of an ISO timestamp, "" when there is none. */
    fun isoDate(ts: String): String = if (Regex("^\\d{4}-\\d{2}-\\d{2}").containsMatchIn(ts)) ts.take(10) else ""
}
