package io.bigmoeonedge.app.engine

/**
 * The settings form as docs/screens.md ("Settings") describes it, worked out from the parameter
 * table alone: "Set by you" first, every value the person set, then one card per group in the
 * table's group order, each listing the rows the table marks for a form (`form`) that the person has
 * not set, in the table's order, and where each value came from. Each row appears once on the page.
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

/**
 * The cards for [params]: the rows the table offers a form, and the rows in [pinned] whatever the
 * table says (a row a link points at is shown so the link lands), less the rows in [mine]: a value
 * the person set lives in "Set by you" ([setByYou]) and comes back to its group when reset. A card
 * left with no row is dropped.
 */
fun settingsCards(params: List<ParamSpec>, pinned: Set<String> = emptySet(), mine: Set<String> = emptySet()): List<SettingsCard> {
    return ParamSpec.grouped(params).mapNotNull { (_, rows) ->
        val first = rows.first()
        val shown = rows.filter { (it.form || it.key in pinned) && it.key !in mine }
        if (shown.isEmpty()) return@mapNotNull null
        SettingsCard(
            group = first.group,
            label = first.groupLabel.ifEmpty { first.group },
            help = first.groupHelp,
            readOnly = first.groupReadOnly,
            params = shown,
        )
    }
}

/**
 * Whether a client may set a row over the API: every row but a path, which is given at launch, except
 * where its group is read-only (the model a load chose, shown with no control).
 */
fun ParamSpec.settable(): Boolean = type != "path" || groupReadOnly

/**
 * Advanced settings: every other row a client may set, the ones the form leaves to the plan (which
 * devices run the prompt and the answer, the cache, the reads, the experimental and debug knobs),
 * cut into the same group cards in the same order, less the rows in [mine] ("Set by you" lists
 * them), so each row still appears once on the page. Same rule as the web UI's `advancedCards`.
 */
fun advancedCards(params: List<ParamSpec>, mine: Set<String> = emptySet()): List<SettingsCard> {
    return ParamSpec.grouped(params).mapNotNull { (_, rows) ->
        val first = rows.first()
        val shown = rows.filter { !it.form && it.settable() && !it.groupReadOnly && it.key !in mine }
        if (shown.isEmpty()) return@mapNotNull null
        SettingsCard(group = first.group, label = first.groupLabel.ifEmpty { first.group }, help = first.groupHelp, readOnly = false, params = shown)
    }
}

/**
 * What "reset all my values" removes: the person's own values, never a key the server was launched
 * with and never a row of a read-only group (the model a load chose), which the form could not set back.
 */
fun resettableKeys(userKeys: Collection<String>, launchKeys: Set<String>, params: List<ParamSpec>): List<String> {
    val readOnly = params.filter { it.groupReadOnly }.map { it.key }.toSet()
    return userKeys.filter { it !in launchKeys && it !in readOnly }
}

/** Where a value came from, in the one chip a row carries. */
enum class ValueSource(val chip: String) { YOU("set by you"), PLAN("from the plan"), DEFAULT("default") }

private fun PlanDecision.isSet() = group.ifEmpty { "set" } == "set"

/** The person's value wins; else a plan that decided the row; else the server's default. */
fun valueSource(userSet: Boolean, decision: PlanDecision?): ValueSource = when {
    userSet -> ValueSource.YOU
    decision != null && decision.isSet() -> ValueSource.PLAN
    else -> ValueSource.DEFAULT
}

/** The choices a `multiple` row's value holds: its names split at ',', every choice for `all`, none for
 *  its empty value or anything that names no choice ("auto"). Same rule as the web UI. */
fun multiSelected(spec: ParamSpec, value: Any?): List<String> {
    val all = spec.choices.map { it.first }
    val text = value?.let { paramValueText(it) } ?: return emptyList()
    if (text == "all") return all
    return text.split(',').filter { it in all }
}

/** What a `multiple` row stores for the ticked choices: their values in the row's order joined by ',',
 *  or its empty value with none. */
fun multiValue(spec: ParamSpec, ticked: Collection<String>): String {
    val chosen = spec.choices.map { it.first }.filter { it in ticked }
    return if (chosen.isEmpty()) spec.emptyValue else chosen.joinToString(",")
}

/**
 * What a row's "Automatic" currently comes to: the row's own choice labels for the value in force, else
 * for the plan's value, else the plan's words; empty when nothing says. Same rule as the web UI.
 */
fun automaticNow(spec: ParamSpec, value: Any?, decision: PlanDecision?): String {
    fun label(v: Any?): String? {
        val text = v?.let { paramValueText(it) }?.takeIf { it.isNotEmpty() } ?: return null
        if (spec.multiple) {
            if (text == spec.emptyValue) return spec.emptyLabel.ifEmpty { null }
            val names = multiSelected(spec, text)
            if (names.isEmpty()) return null
            return names.joinToString(", ") { n -> spec.choices.firstOrNull { it.first == n }?.second ?: n }
        }
        return spec.choices.firstOrNull { it.first == text }?.second
    }
    return label(value) ?: label(decision?.value) ?: decision?.valueText.orEmpty()
}

/** True when the plan decided this row and the value in force is not the one it decided. */
fun differsFromPlan(value: Any?, decision: PlanDecision?): Boolean {
    if (decision == null || !decision.isSet() || value == null) return false
    return !(sameValue(value, decision.value) || paramValueText(value) == decision.value)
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

fun ParamSpec.isDefault(value: Any?): Boolean = value == null || sameValue(default, value)

/**
 * Whether the configuration names what a load opens: a row of a read-only group (the one a client
 * sets with a control of its own, from Models) holds a value. Read from the table, so no key is named.
 */
fun loadTargetChosen(params: List<ParamSpec>?, cfg: ConfigState?): Boolean =
    cfg != null && params.orEmpty().any { it.groupReadOnly && paramValueText(cfg.value(it.key)).isNotEmpty() }

/**
 * "Set by you": every row whose value the person set, on the form or off it, in table order, so
 * each can be seen and reset in one place. A read-only group's row (the model, chosen on Models) is
 * not one: the form cannot set it back, as with "reset all" ([resettableKeys]).
 */
fun setByYou(params: List<ParamSpec>, cfg: ConfigState): List<ParamSpec> =
    params.filter { it.key in cfg.userKeys && !it.groupReadOnly }
