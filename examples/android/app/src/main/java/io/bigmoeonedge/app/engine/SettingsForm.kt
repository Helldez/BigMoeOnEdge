package io.bigmoeonedge.app.engine

/**
 * The settings form as docs/screens.md ("Settings") describes it, worked out from the parameter
 * table alone: one card per group in the table's group order, each listing the rows the table marks
 * for a form (`form`), in the table's order, whoever set them. Only the answer's groups: a row about
 * how this machine runs it ([onMachine]) lives on the Machine screen ([machineGroups]).
 * Nothing here names a group or a parameter. Same rules as the web UI (ui/src/lib/schema.ts).
 */

/** One settings card: a group of the table and the rows of it the form shows, in table order. */
data class SettingsCard(
    val group: String,
    val label: String,
    val help: String,
    /** Shown, not edited: a front-end sets it with a control of its own. */
    val readOnly: Boolean,
    val params: List<ParamSpec>,
)

/** The cards for [params]: the rows the table offers a form. A card left with no row is dropped. */
fun settingsCards(params: List<ParamSpec>): List<SettingsCard> = cardsOf(params) { !it.onMachine() && it.form }

private fun cardsOf(params: List<ParamSpec>, keep: (ParamSpec) -> Boolean): List<SettingsCard> =
    ParamSpec.grouped(params).mapNotNull { (_, rows) ->
        val first = rows.first()
        val shown = rows.filter(keep)
        if (shown.isEmpty()) return@mapNotNull null
        SettingsCard(first.group, first.groupLabel.ifEmpty { first.group }, first.groupHelp, first.groupReadOnly, shown)
    }

/**
 * Whether a client may set a row over the API: every row but a path, which is given at launch, except
 * where its group is read-only (the model a load chose, shown with no control).
 */
fun ParamSpec.settable(): Boolean = type != "path" || groupReadOnly

/**
 * Advanced settings: every other row about the answer a client may set that the form leaves out
 * (the experimental and debug ones among them), cut into the same group cards in the same order.
 * Same rule as the web UI's `advancedCards`.
 */
fun advancedCards(params: List<ParamSpec>): List<SettingsCard> =
    cardsOf(params) { !it.onMachine() && !it.form && it.settable() && !it.groupReadOnly }

/** How many of [params] the person set: what a closed card says, so nothing they set is out of sight. */
fun yoursIn(params: List<ParamSpec>, userKeys: Collection<String>): Int = params.count { !it.groupReadOnly && it.key in userKeys }

/**
 * What "reset all my values" removes: the person's own values, never a key the server was launched
 * with and never a row of a read-only group (the model a load chose), which the form could not set back.
 */
fun resettableKeys(userKeys: Collection<String>, launchKeys: Set<String>, params: List<ParamSpec>): List<String> {
    val readOnly = params.filter { it.groupReadOnly }.map { it.key }.toSet()
    return userKeys.filter { it !in launchKeys && it !in readOnly }
}

private fun PlanDecision.isSet() = group.ifEmpty { "set" } == "set"

/** The listed choice a value is, as its value and its words, or null. */
fun choiceOf(spec: ParamSpec, value: Any?): Pair<String, String>? {
    val text = paramValueText(value)
    return if (value == null) null else spec.choices.firstOrNull { it.first == text || sameValue(value, it.first) }
}

/** A value as a person reads it: its choice's words, its name ("off"), else itself with its unit. */
fun valueText(spec: ParamSpec, value: Any?): String {
    if (value == null) return ""
    (choiceOf(spec, value)?.second ?: spec.specialLabel(value))?.let { return it }
    val text = paramValueText(value)
    return if (spec.unit != null && value is Number) "$text ${spec.unit}" else text
}

/**
 * What a row's "Automatic" currently comes to: who the plan says computes it, else the words for the
 * value in force, else the plan's; empty when nothing says ("auto" says nothing). Same rule as the web UI.
 */
fun automaticNow(spec: ParamSpec, value: Any?, decision: PlanDecision?): String {
    val planned = decision?.takeIf { it.isSet() }?.valueText.orEmpty()
    val text = decision?.nowText.orEmpty().ifEmpty { choiceOf(spec, value)?.second.orEmpty() }.ifEmpty { planned }.ifEmpty { valueText(spec, value) }
    return if (text == "auto") "" else text
}

/** Value equality across the JSON types a parameter can take ("auto" against 4096, 8 against "8", 8 against 8.0). */
fun sameValue(a: Any?, b: Any?): Boolean {
    if (a == b) return true
    if (a == null || b == null) return false
    fun num(x: Any): Double? = when (x) {
        is Number -> x.toDouble()
        is String -> x.trim().takeIf { it.isNotEmpty() }?.toDoubleOrNull()
        else -> null
    }
    if (a is Number || b is Number) {
        val x = num(a)
        val y = num(b)
        return x != null && y != null && x == y
    }
    return false
}

/**
 * Whether the configuration names what a load opens: a row of a read-only group (the one a client
 * sets with a control of its own, from Models) holds a value. Read from the table, so no key is named.
 */
fun loadTargetChosen(params: List<ParamSpec>?, cfg: ConfigState?): Boolean =
    cfg != null && params.orEmpty().any { it.groupReadOnly && paramValueText(cfg.value(it.key)).isNotEmpty() }
