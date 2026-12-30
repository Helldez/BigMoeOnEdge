import Foundation

/// One row of the engine's parameter table, as `GET /api/params` describes it. The settings screen
/// is rendered from these and nothing else: it knows no parameter by name, so a knob added to the
/// engine appears with no app change. The schema the web UI and the Android app render from.
public struct ParamSpec: Equatable, Sendable, Identifiable {
    public enum Kind: String, Sendable { case bool, int, float, choice, path, text }
    public enum Level: String, Sendable, CaseIterable { case basic, advanced, experimental, debug }
    public enum Scope: String, Sendable { case session, request }

    public struct Choice: Equatable, Sendable, Hashable {
        public let value: String
        public let label: String
        /// A plan's finding against it, in the server's words: short, and the sentence.
        public var verdict: String = ""
        public var verdictWhy: String = ""
        /// Entries of one physical card (one per backend that drives it) share this: of them, one is
        /// ticked. Empty for an entry on its own.
        public var card: String = ""

        public init(value: String, label: String, verdict: String = "", verdictWhy: String = "", card: String = "") {
            self.value = value
            self.label = label
            self.verdict = verdict
            self.verdictWhy = verdictWhy
            self.card = card
        }
    }

    /// What raising the value does, or lowering it (on and off, for a switch), under its word.
    public struct Effect: Equatable, Sendable, Hashable {
        public let label: String
        public let text: String
    }

    /// A value that means something other than its number (`0` is off), as the value's text.
    public struct Special: Equatable, Sendable, Hashable {
        public let value: String
        public let label: String
    }

    public let key: String
    public let label: String
    public let kind: Kind
    public let group: String
    public let groupLabel: String
    /// The group's place in the form (`group_order`); nil from a server that does not send it.
    public let groupOrder: Int?
    /// The group's one line, under its title.
    public let groupHelp: String
    /// The group is set with a control of its own (the model, from Models): shown, not edited.
    public let groupReadOnly: Bool
    /// Where a front-end shows the group (`group_place`): `answer` (what the reply is, in Settings)
    /// or `machine` (how this machine runs it, on Machine beside the plan). Absent: the answer's.
    public let groupPlace: String
    /// The part of the machine a machine group is about (`group_part`: compute, memory, storage),
    /// whose picture goes beside it; empty for none.
    public let groupPart: String
    public let level: Level
    /// The table offers the row on a settings form (`form`): the short list every front-end shows.
    public let form: Bool
    public let scope: Scope
    public let help: String
    /// The longer explanation folded under the help (`details`); empty where the table has none.
    public let details: String
    public let flag: String
    public let min: Double?
    public let max: Double?
    public let unit: String?
    /// What a person usually sets: guidance, not a limit.
    public let typical: ClosedRange<Double>?
    public let special: [Special]
    public let acceptsAuto: Bool
    /// Changes the reply: the screen marks it.
    public let lossy: Bool
    public let choices: [Choice]
    public let defaultValue: JSON
    /// Another value than the listed `choices` may be typed.
    public let custom: Bool
    /// The value is a file that goes with the model: `choices` are the ones found, and another is
    /// picked with the system's file picker.
    public let file: Bool
    /// Several choices may hold at once: a form ticks them and stores their values joined by ',', or
    /// `emptyValue` (named `emptyLabel`) with none ticked.
    public let multiple: Bool
    public let emptyValue: String
    public let emptyLabel: String
    /// What having no value of the person's is called ("Automatic", "Default"): a form offers it
    /// first, and taking it removes theirs. Empty on a row no form edits.
    public let automaticLabel: String
    public let effects: [Effect]

    public var id: String { key }

    /// A row about how this machine runs the model: the Machine screen holds it, beside the plan.
    public var onMachine: Bool { groupPlace == "machine" }

    public init(_ j: JSON) {
        key = j["key"].string(or: "")
        label = j["label"].string(or: key)
        kind = Kind(rawValue: j["type"].string(or: "text")) ?? .text
        group = j["group"].string(or: "")
        groupLabel = j["group_label"].string(or: group)
        groupOrder = j["group_order"].int
        groupHelp = j["group_help"].string(or: "")
        groupReadOnly = j["group_read_only"].bool(or: false)
        groupPlace = j["group_place"].string(or: "answer")
        groupPart = j["group_part"].string(or: "")
        // No level is a basic row; a level this app does not know yet is taken as the deepest, so
        // a new kind of row is left off the form rather than shown with the recommended ones.
        level = Level(rawValue: j["level"].string(or: "basic")) ?? .debug
        // A server from before `form` offered its basic rows first: those are the form there.
        form = j["form"].bool(or: level == .basic)
        scope = Scope(rawValue: j["scope"].string(or: "session")) ?? .session
        help = j["help"].string(or: "")
        details = j["details"].string(or: "")
        // A switch has no flag that takes a value: its own switches name it.
        let valued = j["flag"].string(or: "")
        flag = valued.isEmpty ? (j["switches"].array ?? []).map { $0["flag"].string(or: "") }.joined(separator: " ") : valued
        min = j["min"].double
        max = j["max"].double
        let u = j["unit"].string(or: "")
        unit = u.isEmpty ? nil : u
        if let lo = j["typical"]["min"].double, let hi = j["typical"]["max"].double, lo <= hi {
            typical = lo...hi
        } else {
            typical = nil
        }
        special = (j["special"].array ?? []).compactMap {
            let l = $0["label"].string(or: "")
            return $0["value"].isNull || l.isEmpty ? nil : Special(value: $0["value"].display, label: l)
        }
        acceptsAuto = j["accepts_auto"].bool(or: false)
        lossy = j["lossy"].bool(or: false)
        choices = (j["choices"].array ?? []).map {
            let v = $0["value"].display
            let l = $0["label"].string(or: "")
            return Choice(value: v, label: l.isEmpty ? v : l,
                          verdict: $0["verdict"]["badge"].string(or: ""), verdictWhy: $0["verdict"]["why"].string(or: ""),
                          card: $0["card"].string(or: ""))
        }
        defaultValue = j["default"]
        custom = j["custom"].bool(or: false)
        file = j["file"].bool(or: false)
        multiple = j["multiple"].bool(or: false)
        emptyValue = j["empty_value"].string(or: "")
        emptyLabel = j["empty_label"].string(or: "")
        automaticLabel = j["automatic_label"].string(or: "")
        effects = (j["effects"].array ?? []).map { Effect(label: $0["label"].string(or: ""), text: $0["text"].string(or: "")) }
    }

    public static func parse(_ j: JSON) -> [ParamSpec] { (j.array ?? []).map(ParamSpec.init) }

    /// Groups in the table's group order (`group_order`, else where a group first appears), each
    /// with its rows in the table's order.
    public static func grouped(_ specs: [ParamSpec]) -> [(label: String, rows: [ParamSpec])] {
        var order: [String] = []
        var by: [String: [ParamSpec]] = [:]
        for s in specs {
            if by[s.group] == nil {
                order.append(s.group)
                by[s.group] = []
            }
            by[s.group]!.append(s)
        }
        // Sorted on (order, first appearance): Swift's sort is not stable, so the position breaks ties.
        let sorted = order.enumerated().sorted { a, b in
            let oa = by[a.element]!.first!.groupOrder ?? Int.max
            let ob = by[b.element]!.first!.groupOrder ?? Int.max
            return oa != ob ? oa < ob : a.offset < b.offset
        }.map(\.element)
        return sorted.map { (by[$0]!.first!.groupLabel, by[$0]!) }
    }

    /// What a field's text becomes on the wire: the JSON type the schema says (`bool`, `int`,
    /// `float`) or a string (`choice`, `path`, `text`, and the literal `auto` where the row accepts
    /// it). Nil when the text is not a value of that type: the field shows the problem and nothing
    /// is sent. Bounds are the server's to enforce, and it says so in `rejected`.
    public func value(fromText text: String) -> JSON? {
        let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if acceptsAuto && t == "auto" { return .string("auto") }
        switch kind {
        case .bool:
            switch t {
            case "true": return .bool(true)
            case "false": return .bool(false)
            default: return nil
            }
        case .int: return Int64(t).map(JSON.int)
        case .float: return Double(t).flatMap { $0.isFinite ? JSON.double($0) : nil }
        case .choice, .path, .text: return .string(t)
        }
    }

    /// The limits as they follow a sentence (", accepted from 1 to 64"), empty without any. Shown beside
    /// a refused value and behind the "?": the typical range is the guide.
    public var rangeText: String {
        guard let min else { return "" }
        let fmt: (Double) -> String = { JSON.double($0).display }
        // An older server sends the type's largest value as the upper limit, which says nothing to a person.
        guard let max, max < Double(Int32.max) else { return Words.t("param.rangeFrom", ["min": fmt(min)]) }
        return Words.t("param.range", ["min": fmt(min), "max": fmt(max)])
    }

    /// The setting's default and the values it accepts, as the line under its command says them.
    public var defaultText: String {
        let value = defaultValue.display
        return "\(Words.t("param.default")) \(value.isEmpty ? Words.t("param.none") : value)\(rangeText)"
    }

    /// The name of `value` when it is a special one ("off" for 0), whatever JSON type carries it.
    public func specialLabel(_ value: JSON) -> String? {
        let text = value.display
        return special.first { $0.value == text }?.label
    }
}
