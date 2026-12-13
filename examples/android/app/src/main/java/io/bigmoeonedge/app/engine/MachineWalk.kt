package io.bigmoeonedge.app.engine

/**
 * The Machine screen's walk through the settings, worked out from the parameter table and the plan
 * alone: one step per group the table places on the machine (`group_place: machine`), in the table's
 * group order, with the part of the machine it is about (`group_part`). A step's rows are in the
 * table's order: the ones a form offers and the ones the plan settled in [MachineGroup.rows], the
 * rest in [MachineGroup.more]. Who set a row never moves it: a row that changed place while it was
 * being edited took the field from under the person.
 * Nothing here names a group or a parameter. Same rules as the web UI (ui/src/lib/machine.ts).
 */
data class MachineGroup(
    val group: String,
    val label: String,
    val help: String,
    val part: String,
    val rows: List<ParamSpec>,
    val more: List<ParamSpec>,
    /** How many of its rows the person set. */
    val yours: Int,
)

/** The plan's decisions that are settings: what it set or looked at and left, by parameter. */
private fun decidedKeys(decisions: List<PlanDecision>): Set<String> =
    decisions.filter { it.group.ifEmpty { "set" } in setOf("set", "kept") }.map { it.knob }.toSet()

/** [settled]: the rows the server says the plan settled, whatever their level; null where it does not say. */
fun machineGroups(
    decisions: List<PlanDecision>,
    settled: List<String>?,
    params: List<ParamSpec>,
    userKeys: Collection<String>,
): List<MachineGroup> {
    val open = settled?.toSet() ?: decidedKeys(decisions)
    fun everyday(p: ParamSpec) = p.form || p.key in open
    return ParamSpec.grouped(params.filter { it.onMachine() && it.settable() && !it.groupReadOnly }).map { (_, rows) ->
        val first = rows.first()
        MachineGroup(
            group = first.group,
            label = first.groupLabel.ifEmpty { first.group },
            help = first.groupHelp,
            part = first.groupPart,
            rows = rows.filter(::everyday),
            more = rows.filterNot(::everyday),
            yours = yoursIn(rows, userKeys).size,
        )
    }
}

/** The settings about the answer the plan decided (the context, say): no step of the walk holds them. */
fun outsideWalk(decisions: List<PlanDecision>, params: List<ParamSpec>): List<ParamSpec> {
    val decided = decidedKeys(decisions)
    return params.filter { it.key in decided && !it.onMachine() && it.settable() && !it.groupReadOnly }
}

/** The step a parameter lives in, by its index in [groups]; -1 when no step holds it. */
fun groupOfKey(groups: List<MachineGroup>, key: String): Int =
    groups.indexOfFirst { g -> g.rows.any { it.key == key } || g.more.any { it.key == key } }

/** The picture of a part of the machine, as the mat draws it: the device that writes the answer, the memory or the storage. */
fun partPicture(p: PlanResult, part: String): PlanPicture? = when (part) {
    "memory" -> p.host?.memoryPicture
    "storage" -> p.host?.storagePicture
    "compute" -> (p.devices.firstOrNull { it.status == "used" } ?: p.devices.firstOrNull())?.picture
    else -> null
}
