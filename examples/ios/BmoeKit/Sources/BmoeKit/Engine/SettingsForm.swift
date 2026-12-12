import Foundation

/// The settings form (docs/screens.md, "Settings"): one card per group of the parameter table
/// holding the rows the table offers on a form (`form`), whoever set them. Only the rows about the
/// answer: the ones about how this machine runs it (`group_place: machine`) are in the Wizard's steps
/// (`MachineWalk`) and in Advanced settings, which hold every row the cards leave out. All of it from `GET /api/params` and `GET /api/config`; no group or parameter is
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

    /// Advanced settings: every row a client may set that is not in the cards above them, cut into the
    /// same group cards in the same order: one page holds every setting, the Wizard's among them. The
    /// web UI's `advancedCards`.
    public static func advancedCards(_ params: [ParamSpec]) -> [Card] {
        grouped(params) { ($0.onMachine || !$0.form) && settable($0) && !$0.groupReadOnly }
    }

    /// The rows the person set, wherever each belongs: the "Set by you" card, and the count a closed
    /// card shows, so nothing they set is out of sight.
    public static func yours(_ rows: [ParamSpec], userKeys: Set<String>) -> [ParamSpec] {
        rows.filter { settable($0) && !$0.groupReadOnly && userKeys.contains($0.key) }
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

    /// What a load opens now, or empty: the path of a read-only group's row (one a client sets with a
    /// control of its own, the model from Models), so no key is named. The files that go with a model
    /// are its own, so the table is read again when this changes.
    public static func loadTarget(_ params: [ParamSpec], config: ConfigState?) -> String {
        guard let config else { return "" }
        return params.lazy.filter { $0.groupReadOnly && $0.kind == .path }.map { config[$0.key].display }.first { !$0.isEmpty } ?? ""
    }

    /// Whether there is something to plan or load for: a load target is chosen, or a model is loaded.
    public static func loadTargetChosen(_ params: [ParamSpec], config: ConfigState?, info: ServerInfo?) -> Bool {
        info?.model != nil || !loadTarget(params, config: config).isEmpty
    }

    /// The file name of the model a plan is for, without its folder, or nil with none: the plan's
    /// own `model` when one is shown, else the model a load would open (a path in a read-only
    /// group, the model from Models), else the loaded one. The Plan screen's "For <name>".
    public static func planTarget(_ plan: PlanResult?, params: [ParamSpec], config: ConfigState?,
                                  info: ServerInfo?) -> String?
    {
        let chosen = loadTarget(params, config: config)
        let loaded = info?.model.map { $0.path.isEmpty ? $0.name : $0.path }
        let shown = plan.flatMap { $0.available && !$0.model.isEmpty ? $0.model : nil }
        guard let path = [shown, chosen, loaded].compactMap({ $0 }).first(where: { !$0.isEmpty }) else { return nil }
        return fileName(path)
    }

    /// A path's last part. One written on another system may carry its separators: either ends the folder.
    static func fileName(_ path: String) -> String {
        path.split(whereSeparator: { $0 == "/" || $0 == "\\" }).last.map(String.init) ?? path
    }

    /// The listed choice a value is, or nil.
    public static func choiceOf(_ spec: ParamSpec, _ value: JSON) -> ParamSpec.Choice? {
        if value.isNull { return nil }
        return spec.choices.first { $0.value == value.display || value.sameValue(as: .string($0.value)) }
    }

    /// The values a `multiple` row's value holds: its names split at ',', every card once for `all`, none
    /// for its empty value or anything that names no choice ("auto"). Same rule as the web UI.
    public static func tickedIn(_ spec: ParamSpec, _ value: JSON) -> [String] {
        if value.isNull { return [] }
        if value.display == "all" {
            var seen = Set<String>()
            return spec.choices.filter { $0.card.isEmpty || seen.insert($0.card).inserted }.map(\.value)
        }
        let names = value.display.split(separator: ",").map(String.init)
        return spec.choices.map(\.value).filter(names.contains)
    }

    /// What a `multiple` row stores once `choice` is ticked or cleared: the values in the row's order,
    /// one per card, or its empty value with none.
    public static func withTick(_ spec: ParamSpec, _ ticked: [String], _ choice: ParamSpec.Choice, _ on: Bool) -> String {
        let kept = spec.choices.filter { c in
            if c.value == choice.value { return on }
            return ticked.contains(c.value) && !(on && !c.card.isEmpty && c.card == choice.card)
        }
        return kept.isEmpty ? spec.emptyValue : kept.map(\.value).joined(separator: ",")
    }

    /// The words of the choice a value is, of each of them on a `multiple` row, or empty.
    private static func choiceText(_ spec: ParamSpec, _ value: JSON) -> String {
        if value.isNull { return "" }
        guard spec.multiple else { return choiceOf(spec, value)?.label ?? "" }
        if value.display == spec.emptyValue { return spec.emptyLabel }
        let ticked = tickedIn(spec, value)
        return spec.choices.filter { ticked.contains($0.value) }.map(\.label).joined(separator: " + ")
    }

    /// A value as a person reads it: its choice's words, its name ("off"), a file by its name, else
    /// itself with its unit.
    public static func valueText(_ spec: ParamSpec, _ value: JSON) -> String {
        if value.isNull { return "" }
        let named = choiceText(spec, value)
        if !named.isEmpty { return named }
        if let words = spec.specialLabel(value) { return words }
        if spec.file { return fileName(value.display) }
        guard let unit = spec.unit, value.double != nil else { return value.display }
        return "\(value.display) \(unit)"
    }

    /// What a row's "Automatic" currently comes to: who the plan says computes it, else the words for
    /// the value in force, else the plan's; empty when nothing says ("auto" says nothing). Same rule
    /// as the web UI.
    public static func automaticNow(_ spec: ParamSpec, _ value: JSON, _ decision: PlanDecision?) -> String {
        let planned = decision.flatMap { $0.isSet ? $0.valueText : nil } ?? ""
        let said = [decision?.nowText ?? "", choiceText(spec, value), planned, valueText(spec, value)]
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
