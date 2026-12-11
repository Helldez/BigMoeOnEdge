import Foundation

/// The settings form (docs/screens.md, "Settings"): "Set by you", every row holding a value the
/// person set, then one card per group of the parameter table holding the other rows the table
/// offers on a form (`form`), and where each value came from. Only the rows about the answer: the
/// ones about how this machine runs it (`group_place: machine`) live on Machine, in `MachineWalk`.
/// Each row appears once. All of it from `GET /api/params` and `GET /api/config`; no group or
/// parameter is named here. The web UI's `lib/schema.ts`.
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
    /// appears), rows in table order. A row is shown when the table offers it on a form or its key
    /// is in `revealed` (a row a link points at, which has to be somewhere to land on), and its key
    /// is not in `setByYou` (those live in "Set by you"; a reset sends one back to its group). A
    /// card left with no row is dropped.
    public static func cards(_ params: [ParamSpec], revealed: Set<String> = [], setByYou: Set<String> = []) -> [Card] {
        grouped(params) { !$0.onMachine && ($0.form || revealed.contains($0.key)) && !setByYou.contains($0.key) }
    }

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
    /// experimental and debug ones among them), cut into the same group cards in the same order, less the rows in `setByYou`, so each
    /// row still appears once on the page. The web UI's `advancedCards`.
    public static func advancedCards(_ params: [ParamSpec], setByYou: Set<String> = []) -> [Card] {
        grouped(params) { !$0.onMachine && !$0.form && settable($0) && !$0.groupReadOnly && !setByYou.contains($0.key) }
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

    /// "Set by you": every row holding a value the person set, on the form or not, in table order,
    /// so each can be seen and reset in one place. Not a row of a read-only group: the model is
    /// chosen in Models and a reset does not remove it.
    public static func setByYou(_ params: [ParamSpec], config: ConfigState?) -> [ParamSpec] {
        guard let config else { return [] }
        return params.filter { config.userKeys.contains($0.key) && !$0.groupReadOnly }
    }

    /// Where a value came from, in the one chip a row carries.
    public enum Source: Equatable, Sendable {
        case you, plan, standard

        /// The chip's words.
        public var text: String {
            switch self {
            case .you: return Words.t("param.source.you")
            case .plan: return Words.t("param.source.plan")
            case .standard: return Words.t("param.source.default")
            }
        }
    }

    /// The person's value wins; else a plan that decided the row; else the server's default.
    public static func source(userSet: Bool, decision: PlanDecision?) -> Source {
        if userSet { return .you }
        if let decision, decision.isSet { return .plan }
        return .standard
    }

    /// The plan decided this row and the value in force is not the one it decided: the row offers
    /// "Use plan value", which removes the person's value so the plan's applies.
    public static func differsFromPlan(_ value: JSON, _ decision: PlanDecision?) -> Bool {
        guard let decision, decision.isSet, !value.isNull else { return false }
        return !(value.sameValue(as: .string(decision.value)) || value.display == decision.value)
    }

    /// The choice a value is one of (a card by any of its backends), or nil.
    public static func choiceOf(_ spec: ParamSpec, _ value: String) -> ParamSpec.Choice? {
        spec.choices.first { $0.value == value || $0.values.contains(value) }
    }

    /// The values a `multiple` row's value holds, each one of its choices': its names split at ',',
    /// every choice for `all`, none for its empty value or anything that names no choice ("auto").
    /// Same rule as the web UI.
    public static func multiSelected(_ spec: ParamSpec, _ value: JSON) -> [String] {
        if value.isNull { return [] }
        let text = value.display
        if text == "all" { return spec.choices.map(\.value) }
        return text.split(separator: ",").map(String.init).filter { choiceOf(spec, $0) != nil }
    }

    /// What a `multiple` row stores for the ticked values: one per choice, in the row's order, joined
    /// by ',', or its empty value with none.
    public static func multiValue(_ spec: ParamSpec, _ ticked: [String]) -> String {
        let chosen = spec.choices.compactMap { c in c.values.first { ticked.contains($0) } }
        return chosen.isEmpty ? spec.emptyValue : chosen.joined(separator: ",")
    }

    /// The ticked values with one choice moved to another of its values (a card to another backend).
    public static func withBackend(_ ticked: [String], _ choice: ParamSpec.Choice, _ to: String) -> [String] {
        ticked.filter { !choice.values.contains($0) && $0 != choice.value } + [to]
    }

    /// What a row's "Automatic" currently comes to: who the plan says computes it, else the row's own
    /// choice labels for the value in force or the plan's, else the plan's words; empty when nothing
    /// says. Same rule as the web UI.
    public static func automaticNow(_ spec: ParamSpec, _ value: JSON, _ decision: PlanDecision?) -> String {
        if let now = decision?.nowText, !now.isEmpty { return now }
        func label(_ v: String?) -> String? {
            guard let v, !v.isEmpty else { return nil }
            if spec.multiple {
                if v == spec.emptyValue { return spec.emptyLabel.isEmpty ? nil : spec.emptyLabel }
                let names = multiSelected(spec, .string(v))
                if names.isEmpty { return nil }
                return names.map { n in choiceOf(spec, n)?.label ?? n }.joined(separator: ", ")
            }
            return choiceOf(spec, v)?.label
        }
        return label(value.isNull ? nil : value.display) ?? label(decision?.value) ?? decision?.valueText ?? ""
    }

    public static func isDefault(_ spec: ParamSpec, _ value: JSON) -> Bool {
        value.isNull || spec.defaultValue.sameValue(as: value)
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
