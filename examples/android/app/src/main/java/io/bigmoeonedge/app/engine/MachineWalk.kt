package io.bigmoeonedge.app.engine

/**
 * The Machine screen's walk through the settings, worked out from the parameter table and the plan
 * alone: one step per group the table places on the machine (`group_place: machine`), in the table's
 * group order, with the part of the machine it is about (`group_part`). A step holds the plan's
 * decisions in it first, in the plan's order; then the group's other rows a person may set, the ones
 * a form offers (or the person set) in [MachineGroup.rows], the deeper ones in [MachineGroup.more].
 * Nothing here names a group or a parameter. Same rules as the web UI (ui/src/lib/machine.ts).
 */
data class MachineGroup(
    val group: String,
    val label: String,
    val help: String,
    val part: String,
    val decisions: List<PlanDecision>,
    val rows: List<ParamSpec>,
    val more: List<ParamSpec>,
    /** How many of its rows the person set. */
    val yours: Int,
)

fun machineGroups(decisions: List<PlanDecision>, params: List<ParamSpec>, userKeys: Collection<String>): List<MachineGroup> {
    val onMachine = params.filter { it.onMachine() && it.settable() && !it.groupReadOnly }
    val byKey = onMachine.associateBy { it.key }
    // The plan's decisions that are parameters of a machine group, once each, in the plan's order.
    val decided = LinkedHashMap<String, PlanDecision>()
    for (d in decisions) {
        if (d.group.ifEmpty { "set" } !in setOf("set", "kept")) continue
        if (d.knob in byKey && d.knob !in decided) decided[d.knob] = d
    }
    return ParamSpec.grouped(onMachine).mapNotNull { (_, rows) ->
        val first = rows.first()
        val left = rows.filter { it.key !in decided }
        val g = MachineGroup(
            group = first.group,
            label = first.groupLabel.ifEmpty { first.group },
            help = first.groupHelp,
            part = first.groupPart,
            decisions = decided.values.filter { byKey.getValue(it.knob).group == first.group },
            rows = left.filter { it.form || it.key in userKeys },
            more = left.filter { !it.form && it.key !in userKeys },
            yours = rows.count { it.key in userKeys },
        )
        g.takeIf { it.decisions.size + it.rows.size + it.more.size > 0 }
    }
}

/** The step a parameter lives in, by its index in [groups]; -1 when no step holds it. */
fun groupOfKey(groups: List<MachineGroup>, key: String): Int =
    groups.indexOfFirst { g -> g.decisions.any { it.knob == key } || g.rows.any { it.key == key } || g.more.any { it.key == key } }

/** The picture of a part of the machine, as the mat draws it: the device that writes the answer, the memory or the storage. */
fun partPicture(p: PlanResult, part: String): PlanPicture? = when (part) {
    "memory" -> p.host?.memoryPicture
    "storage" -> p.host?.storagePicture
    "compute" -> (p.devices.firstOrNull { it.status == "used" } ?: p.devices.firstOrNull())?.picture
    else -> null
}
