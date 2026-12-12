import Foundation

/// The settings form (docs/screens.md, "Settings"): one card per group of the parameter table
/// holding the rows the table offers on a form (`form`), whoever set them. Only the rows about the
/// answer: the ones about how this machine runs it (`group_place: machine`) live on Machine, in
/// `MachineWalk`. All of it from `GET /api/params` and `GET /api/config`; no group or parameter is
/// named here. The web UI's `lib/schema.ts`.
public enum SettingsForm {
    /// One settings card: a group and its shown rows, in table order.
    public struct Card: Equatable, Sendable, Identifiable {
        public let group: String
        public let label: String
        public let help: String
        /// Shown, not edited: a front-end sets it with a control of its own.
        public let readOnly: Bool
        public var rows: [ParamSpec] = []
        public var id: String { group }
    }

    /// The cards for the table, in its group order (`group_order`, else where a group first
    /// appears), rows in table order. A card left with no row is dropped.
    public static func cards(_ params: [ParamSpec]) -> [Card] { grouped(params) { !$0.onMachine && $0.form } }

    /// One card per group of the rows `keep` takes, groups in the table's order, rows in table order.
    static func grouped(_ params: [ParamSpec], keep: (ParamSpec) -> Bool) -> [Card] {
        var order: [String] = []
        var cards: [String: Card] = [:]
        var position: [String: (order: Int, first: Int)] = [:]
        for (i, p) in params.enumerated() {
            if cards[p.group] == nil {
                order.append(p.group)
                cards[p.group] = Card(group: p.group, label: p.groupLabel, help: p.groupHelp, readOnly: p.groupReadOnly)
                position[p.group] = (p.groupOrder ?? Int.max, i)
            }
            guard keep(p) else { continue }
            cards[p.group]!.rows.append(p)
        }
        return order
            .filter { !cards[$0]!.rows.isEmpty }
            .sorted { a, b in
                let pa = position[a]!, pb = position[b]!
                return pa.order != pb.order ? pa.order < pb.order : pa.first < pb.first
            }
            .map { cards[$0]! }
    }

    /// Whether a client may set a row over the API: every row but a path, which is given at launch,
    /// except where its group is read-only (the model a load chose, shown with no control).
    public static func settable(_ p: ParamSpec) -> Bool { p.kind != .path || p.groupReadOnly }

    /// Advanced settings: every other answer row a client may set that the form leaves out (the
    /// experimental and debug ones among them), cut into the same group cards in the same order. The
    /// web UI's `advancedCards`.
    public static func advancedCards(_ params: [ParamSpec]) -> [Card] {
        grouped(params) { !$0.onMachine && !$0.form && settable($0) && !$0.groupReadOnly }
    }

    /// How many of the rows the person set: what a closed card says, so nothing they set is out of sight.
    public static func yours(_ rows: [ParamSpec], userKeys: Set<String>) -> Int {
        rows.filter { !$0.groupReadOnly && userKeys.contains($0.key) }.count
    }

    /// What "Reset all my values" removes: the person's own values, never a key the server was
    /// launched with (the operator's choice for this run) and never a row of a read-only group,
    /// which a client sets with a control of its own (the model a load chose).
    public static func resettable(_ config: ConfigState, params: [ParamSpec]) -> [String] {
        let readOnly = Set(params.filter(\.groupReadOnly).map(\.key))
        // In table order, so the count and the request read the same everywhere.
        let known = params.map(\.key).filter { config.userKeys.contains($0) }
        let rest = config.userKeys.subtracting(known).sorted()
        return (known + rest).filter { !config.launchKeys.contains($0) && !readOnly.contains($0) }
    }

    /// Whether there is something to plan or load for, without naming the parameter that holds it:
    /// a row of a read-only group (one a client sets with a control of its own, the model from
    /// Models) holds a value, or a model is loaded. The Android app's `loadTargetChosen`.
    public static func loadTargetChosen(_ params: [ParamSpec], config: ConfigState?, info: ServerInfo?) -> Bool {
        if info?.model != nil { return true }
        guard let config else { return false }
        return params.contains { $0.groupReadOnly && !config[$0.key].display.isEmpty }
    }

    /// The file name of the model a plan is for, without its folder, or nil with none: the plan's
    /// own `model` when one is shown, else the model a load would open (a path in a read-only
    /// group, the model from Models), else the loaded one. The Plan screen's "For <name>".
    public static func planTarget(_ plan: PlanResult?, params: [ParamSpec], config: ConfigState?,
                                  info: ServerInfo?) -> String?
    {
        let chosen = config.flatMap { c in
            params.lazy.filter { $0.groupReadOnly && $0.kind == .path }.map { c[$0.key].display }.first { !$0.isEmpty }
        }
        let loaded = info?.model.map { $0.path.isEmpty ? $0.name : $0.path }
        let shown = plan.flatMap { $0.available && !$0.model.isEmpty ? $0.model : nil }
        guard let path = [shown, chosen, loaded].compactMap({ $0 }).first(where: { !$0.isEmpty }) else { return nil }
        // A plan made on another system may carry its separators: either ends the folder.
        return path.split(whereSeparator: { $0 == "/" || $0 == "\\" }).last.map(String.init) ?? path
    }

    /// The listed choice a value is, or nil.
    public static func choiceOf(_ spec: ParamSpec, _ value: JSON) -> ParamSpec.Choice? {
        if value.isNull { return nil }
        return spec.choices.first { $0.value == value.display || value.sameValue(as: .string($0.value)) }
    }

    /// A value as a person reads it: its choice's words, its name ("off"), else itself with its unit.
    public static func valueText(_ spec: ParamSpec, _ value: JSON) -> String {
        if value.isNull { return "" }
        if let words = choiceOf(spec, value)?.label ?? spec.specialLabel(value) { return words }
        guard let unit = spec.unit, value.double != nil else { return value.display }
        return "\(value.display) \(unit)"
    }

    /// What a row's "Automatic" currently comes to: who the plan says computes it, else the words for
    /// the value in force, else the plan's; empty when nothing says ("auto" says nothing). Same rule
    /// as the web UI.
    public static func automaticNow(_ spec: ParamSpec, _ value: JSON, _ decision: PlanDecision?) -> String {
        let planned = decision.flatMap { $0.isSet ? $0.valueText : nil } ?? ""
        let said = [decision?.nowText ?? "", choiceOf(spec, value)?.label ?? "", planned, valueText(spec, value)]
        let text = said.first { !$0.isEmpty } ?? ""
        return text == "auto" ? "" : text
    }

    /// Why a typed text is not a value of this row, in a sentence for under its field; nil when it is
    /// one. The bounds are the table's.
    public static func problem(_ spec: ParamSpec, _ text: String) -> String? {
        guard let v = spec.value(fromText: text) else {
            return spec.acceptsAuto ? Words.t("settings.notNumber.auto") : Words.t("settings.notNumber")
        }
        guard let n = v.double, spec.kind == .int || spec.kind == .float else { return nil }
        if let min = spec.min, n < min { return Words.t("settings.atLeast", ["min": JSON.double(min).display]) }
        if let max = spec.max, n > max { return Words.t("settings.atMost", ["max": JSON.double(max).display]) }
        return nil
    }
}

extension PlanDecision {
    /// A setting the plan decided (a decision with no group, from an older server, is one).
    public var isSet: Bool { group != "kept" && group != "notes" }
}

extension JSON {
    /// Equality across the JSON types a parameter takes: `8` and `"8"`, `8` and `8.0`, the same.
    public func sameValue(as other: JSON) -> Bool {
        if self == other { return true }
        switch (self, other) {
        case let (.string(s), _) where other.double != nil:
            return Double(s.trimmingCharacters(in: .whitespaces)) == other.double
        case let (_, .string(s)) where double != nil:
            return Double(s.trimmingCharacters(in: .whitespaces)) == double
        default:
            if let a = double, let b = other.double { return a == b }
            return false
        }
    }
}
