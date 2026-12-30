import Foundation

/// The Machine screen's walk through the settings (docs/screens.md, "Choices"): one step per group
/// of the parameter table the server places on the machine (`group_place: machine`), with the part
/// of the machine it is about (`group_part`). No group or parameter is named here. The web UI's
/// `machineGroups` in `lib/machine.ts`.
public enum MachineWalk {
    public struct Step: Equatable, Sendable, Identifiable {
        public let group: String
        public let label: String
        public let help: String
        /// compute, memory or storage: whose picture the step shows; empty for none.
        public let part: String
        /// The rows a form offers and the ones the plan settled, in table order. Who set a row never
        /// moves it: a row that changed place while it was being edited took the field with it.
        public var rows: [ParamSpec] = []
        /// The group's deeper rows, folded.
        public var more: [ParamSpec] = []
        /// How many of its rows the person set.
        public var yours = 0
        public var id: String { group }
    }

    /// The steps over the table, in its group order: every settable row of a machine group, the
    /// everyday ones first. `settled` is the rows the server says the plan settled, whatever their
    /// level; nil where it does not say.
    public static func steps(_ decisions: [PlanDecision], settled: [String]? = nil, params: [ParamSpec],
                             userKeys: Set<String>) -> [Step] {
        let open = settled.map(Set.init) ?? decidedKeys(decisions)
        let everyday = { (p: ParamSpec) in p.form || open.contains(p.key) }
        return SettingsForm.grouped(params) { $0.onMachine && SettingsForm.settable($0) && !$0.groupReadOnly }.map { c in
            Step(group: c.group, label: c.label, help: c.help, part: c.rows.first?.groupPart ?? "",
                 rows: c.rows.filter(everyday), more: c.rows.filter { !everyday($0) },
                 yours: SettingsForm.yours(c.rows, userKeys: userKeys).count)
        }
    }

    /// The settings about the answer the plan decided (the context, say): no step holds them.
    public static func outside(_ decisions: [PlanDecision], params: [ParamSpec]) -> [ParamSpec] {
        let decided = decidedKeys(decisions)
        return params.filter { decided.contains($0.key) && !$0.onMachine && SettingsForm.settable($0) && !$0.groupReadOnly }
    }

    /// The picture of the part a step is about, as the mat draws it: the device that writes the
    /// answer, the memory or the storage; nil for none.
    public static func picture(_ plan: PlanResult, part: String) -> PlanResult.Picture? {
        switch part {
        case "memory": return plan.host?.memoryPicture
        case "storage": return plan.host?.storagePicture
        case "compute": return (plan.devices.first { $0.status == "used" } ?? plan.devices.first)?.picture
        default: return nil
        }
    }

    /// The plan's decisions that are settings: what it set or looked at and left, by parameter.
    private static func decidedKeys(_ decisions: [PlanDecision]) -> Set<String> {
        Set(decisions.filter { $0.group != "notes" }.map(\.knob))
    }

    /// The index of the step holding `key`, or nil when no step does.
    public static func stepOf(_ steps: [Step], key: String) -> Int? {
        steps.firstIndex { s in
            s.rows.contains { $0.key == key } || s.more.contains { $0.key == key }
        }
    }
}
