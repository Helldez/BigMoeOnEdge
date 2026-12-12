package io.bigmoeonedge.app.engine

import io.bigmoeonedge.app.text.Words
import org.json.JSONArray
import org.json.JSONObject

private inline fun String.indexOfFirst(from: Int, predicate: (Char) -> Boolean): Int {
    for (i in from until length) if (predicate(this[i])) return i
    return -1
}

/**
 * One row of the engine's parameter table, as `GET /api/params` describes it. The settings screen
 * is rendered from these and nothing else: it knows no parameter by name, so a knob added to the
 * engine appears here with no app change. Same schema the web UI renders from.
 */
data class ParamSpec(
    val key: String,
    val label: String,
    val type: String, // bool | int | float | choice | path | text
    val group: String,
    val groupLabel: String,
    val level: String, // basic | advanced | experimental | debug
    /** A settings form offers this row (`form`); a server that does not say offers its basic rows. */
    val form: Boolean,
    val scope: String, // session | request
    val help: String,
    val flag: String,
    val min: Double?,
    val max: Double?,
    val unit: String?,
    val acceptsAuto: Boolean,
    val lossy: Boolean,
    val choices: List<Pair<String, String>>, // value to label
    val default: Any?,
    /** What a person usually sets: guidance, not a limit. */
    val typical: ClosedFloatingPointRange<Double>? = null,
    /** Values that mean something other than their number, as the value's text to its name (0 to off). */
    val special: List<Pair<String, String>> = emptyList(),
    /** The group's place in the form (`group_order`); null from a server that does not send it. */
    val groupOrder: Int? = null,
    /** The longer explanation folded under the help (`details`); empty where the table has none. */
    val details: String = "",
    /** The group's one line of help (`group_help`). */
    val groupHelp: String = "",
    /** The group is set with a control of its own (the model, from Models): shown, not edited. */
    val groupReadOnly: Boolean = false,
    /** Where the group is shown (`group_place`): `answer` (what the reply is) in Settings, `machine` (how
     *  this machine runs it) on the Machine screen beside the plan. An older server sends none: answer. */
    val groupPlace: String = "answer",
    /** The part of the machine a machine group is about (`group_part`: compute, memory, storage), whose
     *  picture goes beside it; empty for none. */
    val groupPart: String = "",
    /** Another value than the listed [choices] may be typed (`custom`). */
    val custom: Boolean = false,
    /** What having no value of the person's is called ("Automatic", "Default"): a form offers it first,
     *  and taking it removes theirs. Empty on a row no form edits. */
    val automaticLabel: String = "",
    /** What raising the value does and what lowering it does (on and off, for a switch), each under its word. */
    val effects: List<Pair<String, String>> = emptyList(),
    /** A plan's finding against a choice, by its value: short to the sentence. */
    val choiceVerdicts: Map<String, Pair<String, String>> = emptyMap(),
    /** The value is a file that goes with the model (`file`): [choices] are the ones found, and another
     *  is picked with the system's file picker. */
    val file: Boolean = false,
    /** Several choices may hold at once (`multiple`): a form ticks them and stores their values joined by
     *  ',', or [emptyValue] (named [emptyLabel]) with none ticked. */
    val multiple: Boolean = false,
    val emptyValue: String = "",
    val emptyLabel: String = "",
    /** The physical card a choice is an entry of, by its value: of one card's entries, one is ticked. */
    val choiceCards: Map<String, String> = emptyMap(),
) {
    /** The name of [value] when it is a special one ("off" for 0), or null. */
    fun specialLabel(value: Any?): String? {
        val text = paramValueText(value)
        return special.firstOrNull { it.first == text }?.second
    }

    companion object {
        fun parse(arr: JSONArray): List<ParamSpec> = (0 until arr.length()).map { i -> of(arr.getJSONObject(i)) }

        fun of(o: JSONObject): ParamSpec {
            val choices = o.optJSONArray("choices")?.let { c ->
                (0 until c.length()).map { i ->
                    val x = c.getJSONObject(i)
                    x.optString("value") to x.optString("label").ifEmpty { x.optString("value") }
                }
            }.orEmpty()
            val verdicts = mutableMapOf<String, Pair<String, String>>()
            val cards = mutableMapOf<String, String>()
            o.optJSONArray("choices")?.let { c ->
                for (i in 0 until c.length()) {
                    val x = c.getJSONObject(i)
                    x.optString("card").takeIf { it.isNotEmpty() }?.let { cards[x.optString("value")] = it }
                    x.optJSONObject("verdict")?.let { v ->
                        verdicts[x.optString("value")] = v.optString("badge") to v.optString("why")
                    }
                }
            }
            val effects = o.optJSONArray("effects")?.let { e ->
                (0 until e.length()).map { i -> e.getJSONObject(i).let { it.optString("label") to it.optString("text") } }
            }.orEmpty()
            val typical = o.optJSONObject("typical")?.let { r ->
                if (r.has("min") && r.has("max")) r.getDouble("min")..r.getDouble("max") else null
            }
            val special = o.optJSONArray("special")?.let { s ->
                (0 until s.length()).map { i ->
                    val x = s.getJSONObject(i)
                    paramValueText(x.opt("value")) to x.optString("label")
                }
            }.orEmpty()
            return ParamSpec(
                key = o.getString("key"),
                file = o.optBoolean("file", false),
                label = o.optString("label", o.getString("key")),
                type = o.optString("type", "text"),
                group = o.optString("group", ""),
                groupLabel = o.optString("group_label", o.optString("group", "")),
                level = o.optString("level", "basic"),
                form = if (o.has("form") && !o.isNull("form")) o.getBoolean("form") else o.optString("level", "basic") == "basic",
                scope = o.optString("scope", "session"),
                help = o.optString("help", ""),
                details = o.optString("details", ""),
                // A switch has no flag that takes a value: its own switches name it.
                flag = o.optString("flag", "").ifEmpty {
                    o.optJSONArray("switches")?.let { s -> (0 until s.length()).joinToString(" ") { s.getJSONObject(it).optString("flag") } }.orEmpty()
                },
                min = if (o.has("min") && !o.isNull("min")) o.getDouble("min") else null,
                max = if (o.has("max") && !o.isNull("max")) o.getDouble("max") else null,
                unit = o.optString("unit").takeIf { it.isNotEmpty() },
                acceptsAuto = o.optBoolean("accepts_auto", false),
                lossy = o.optBoolean("lossy", false),
                choices = choices,
                default = if (o.has("default") && !o.isNull("default")) o.get("default") else null,
                typical = typical,
                special = special,
                groupOrder = if (o.has("group_order") && !o.isNull("group_order")) o.optInt("group_order") else null,
                groupHelp = o.optString("group_help", ""),
                groupReadOnly = o.optBoolean("group_read_only", false),
                groupPlace = o.optString("group_place", "").ifEmpty { "answer" },
                groupPart = o.optString("group_part", ""),
                custom = o.optBoolean("custom", false),
                automaticLabel = o.optString("automatic_label", ""),
                effects = effects,
                choiceVerdicts = verdicts,
                multiple = o.optBoolean("multiple", false),
                emptyValue = o.optString("empty_value", ""),
                emptyLabel = o.optString("empty_label", ""),
                choiceCards = cards,
            )
        }

        /**
         * Groups in the table's group order (`group_order`, else where a group first appears), each
         * with its rows in the table's order.
         */
        fun grouped(specs: List<ParamSpec>): List<Pair<String, List<ParamSpec>>> {
            val order = mutableListOf<String>()
            val by = mutableMapOf<String, MutableList<ParamSpec>>()
            for (s in specs) {
                if (s.group !in by) {
                    order += s.group
                    by[s.group] = mutableListOf()
                }
                by.getValue(s.group) += s
            }
            // sortedBy is stable: groups without an order keep where they first appeared.
            return order.sortedBy { g -> by.getValue(g).first().groupOrder ?: Int.MAX_VALUE }
                .map { g -> (by.getValue(g).first().groupLabel) to by.getValue(g) }
        }
    }
}

/** A row about how this machine runs the model: the Machine screen holds it, beside the plan. */
fun ParamSpec.onMachine(): Boolean = groupPlace == "machine"

/** The setting's default and the values it accepts, as the line under its command says them. */
fun defaultText(spec: ParamSpec): String {
    val range = when {
        spec.min == null -> ""
        spec.max == null -> Words.t("param.rangeFrom", "min" to paramValueText(spec.min))
        else -> Words.t("param.range", "min" to paramValueText(spec.min), "max" to paramValueText(spec.max))
    }
    return "${Words.t("param.default")} ${paramValueText(spec.default).ifEmpty { Words.t("param.none") }}$range"
}

/** A value as the config carries it, rendered for a field: numbers plain, `auto` as is, bools as is. */
fun paramValueText(v: Any?): String = when (v) {
    null -> ""
    is Boolean -> v.toString()
    is Number -> if (v is Double && v == Math.floor(v) && !v.isInfinite()) v.toLong().toString() else v.toString()
    else -> v.toString()
}

/**
 * What a field's text becomes on the wire: the JSON type the schema says (`bool`, `int`, `float`)
 * or a string (`choice`, `path`, `text`, and the literal `auto` where the row accepts it). Null when
 * the text is not a value of that type: the field shows the problem and nothing is sent.
 */
fun paramValueFromText(spec: ParamSpec, text: String): Any? {
    val t = text.trim()
    return when (spec.type) {
        "bool" -> t.toBooleanStrictOrNull()
        "int" -> if (spec.acceptsAuto && t == "auto") "auto" else t.toLongOrNull()
        "float" -> t.toDoubleOrNull()
        else -> t
    }
}
