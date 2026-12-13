package io.bigmoeonedge.app.engine

/**
 * The settings form as docs/screens.md ("Settings") describes it, worked out from the parameter
 * table alone: one card per group in the table's group order, each listing the rows the table marks
 * for a form (`form`), in the table's order, whoever set them. Only the answer's groups: a row about
 * how this machine runs it ([onMachine]) is in the Wizard's steps ([machineGroups]) and in Advanced
 * settings, which hold every row the cards leave out ([advancedCards]).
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
 * Advanced settings: every row a client may set that is not in the cards above them, cut into the
 * same group cards in the same order: one page holds every setting, the Wizard's among them. Same
 * rule as the web UI's `advancedCards`.
 */
fun advancedCards(params: List<ParamSpec>): List<SettingsCard> =
    cardsOf(params) { (it.onMachine() || !it.form) && it.settable() && !it.groupReadOnly }

/** The rows of [params] the person set, wherever each belongs: the "Set by you" card, and the count a
 *  closed card shows, so nothing they set is out of sight. */
fun yoursIn(params: List<ParamSpec>, userKeys: Collection<String>): List<ParamSpec> =
    params.filter { it.settable() && !it.groupReadOnly && it.key in userKeys }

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

/** The values a `multiple` row's value holds: its names split at ',', every card once for `all`, none for
 *  its empty value or anything that names no choice ("auto"). Same rule as the web UI. */
fun tickedIn(spec: ParamSpec, value: Any?): List<String> {
    val text = paramValueText(value)
    val values = spec.choices.map { it.first }
    if (text == "all") return values.distinctBy { spec.choiceCards[it] ?: it }
    val names = text.split(',')
    return values.filter { it in names }
}

/** What a `multiple` row stores once [choice] is ticked or cleared: the values in the row's order, one per
 *  card, or its empty value with none. */
fun withTick(spec: ParamSpec, ticked: Collection<String>, choice: String, on: Boolean): String {
    val card = spec.choiceCards[choice]
    return spec.choices.map { it.first }
        .filter { if (it == choice) on else it in ticked && !(on && card != null && spec.choiceCards[it] == card) }
        .joinToString(",").ifEmpty { spec.emptyValue }
}

/** The words of the choice a value is, of each of them on a `multiple` row, or empty. */
private fun choiceText(spec: ParamSpec, value: Any?): String = when {
    value == null -> ""
    !spec.multiple -> choiceOf(spec, value)?.second.orEmpty()
    paramValueText(value) == spec.emptyValue -> spec.emptyLabel
    else -> tickedIn(spec, value).joinToString(" + ") { v -> choiceOf(spec, v)?.second ?: v }
}

/** A value as a person reads it: its choice's words, its name ("off"), a file by its name, else itself
 *  with its unit. */
fun valueText(spec: ParamSpec, value: Any?): String {
    if (value == null) return ""
    (choiceText(spec, value).ifEmpty { null } ?: spec.specialLabel(value))?.let { return it }
    val text = paramValueText(value).let { if (spec.file) it.substringAfterLast('/') else it }
    return if (spec.unit != null && value is Number) "$text ${spec.unit}" else text
}

/**
 * What a row's "Automatic" currently comes to: who the plan says computes it, else the words for the
 * value in force, else the plan's; empty when nothing says ("auto" says nothing). Same rule as the web UI.
 */
fun automaticNow(spec: ParamSpec, value: Any?, decision: PlanDecision?): String {
    val planned = decision?.takeIf { it.isSet() }?.valueText.orEmpty()
    val text = decision?.nowText.orEmpty().ifEmpty { choiceText(spec, value) }.ifEmpty { planned }.ifEmpty { valueText(spec, value) }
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
 * What a load opens now, or empty: the value of a read-only group's row (the one a client sets with a
 * control of its own, from Models). Read from the table, so no key is named. The files that go with a
 * model are its own, so the table is read again when this changes.
 */
fun loadTarget(params: List<ParamSpec>?, cfg: ConfigState?): String =
    if (cfg == null) "" else params.orEmpty().filter { it.groupReadOnly }.map { paramValueText(cfg.value(it.key)) }.firstOrNull { it.isNotEmpty() }.orEmpty()
