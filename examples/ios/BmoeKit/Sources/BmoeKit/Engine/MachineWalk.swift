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
        /// The plan's decisions in this group that are settings, in the plan's order.
        public var decisions: [PlanDecision] = []
        /// The group's other rows a form offers, or the person set.
        public var rows: [ParamSpec] = []
        /// The group's deeper rows, folded.
        public var more: [ParamSpec] = []
        /// How many of its rows the person set.
        public var yours = 0
        public var id: String { group }
    }

    /// The steps for a plan's decisions over the table, in the table's group order. A decision is a
    /// step's when it is a setting (set, or kept) of a settable row in a machine group; a path or a
    /// row of a read-only group is no step's. A group left with nothing is dropped.
    public static func steps(_ decisions: [PlanDecision], params: [ParamSpec], userKeys: Set<String>) -> [Step] {
        let cards = SettingsForm.grouped(params) { $0.onMachine && SettingsForm.settable($0) && !$0.groupReadOnly }
        let decided = settings(decisions, params: params)
        return cards.map { c in
            let mine = decided.filter { d in c.rows.contains { $0.key == d.knob } }
            let keys = Set(mine.map(\.knob))
            let left = c.rows.filter { !keys.contains($0.key) }
            let offered = { (p: ParamSpec) in p.form || userKeys.contains(p.key) }
            return Step(
                group: c.group, label: c.label, help: c.help, part: c.rows.first?.groupPart ?? "",
                decisions: mine, rows: left.filter(offered), more: left.filter { !offered($0) },
                yours: c.rows.filter { userKeys.contains($0.key) }.count)
        }
    }

    /// The plan's decisions no step holds: a setting of the answer the plan decided (the context,
    /// say). They follow the walk, so every decision stays in view.
    public static func outside(_ decisions: [PlanDecision], params: [ParamSpec], steps: [Step]) -> [PlanDecision] {
        let walked = Set(steps.flatMap { $0.decisions.map(\.knob) })
        return settings(decisions, params: params).filter { !walked.contains($0.knob) }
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

    /// The plan's decisions that are settings of a settable row, once each, in the plan's order.
    private static func settings(_ decisions: [PlanDecision], params: [ParamSpec]) -> [PlanDecision] {
        let byKey = Dictionary(params.map { ($0.key, $0) }, uniquingKeysWith: { first, _ in first })
        var seen: Set<String> = []
        return decisions.filter { d in
            guard d.group != "notes", let p = byKey[d.knob], SettingsForm.settable(p), !p.groupReadOnly,
                  !seen.contains(d.knob) else { return false }
            seen.insert(d.knob)
            return true
        }
    }

    /// The index of the step holding `key`, or nil when no step does.
    public static func stepOf(_ steps: [Step], key: String) -> Int? {
        steps.firstIndex { s in
            s.decisions.contains { $0.knob == key } || s.rows.contains { $0.key == key } || s.more.contains { $0.key == key }
        }
    }
}
