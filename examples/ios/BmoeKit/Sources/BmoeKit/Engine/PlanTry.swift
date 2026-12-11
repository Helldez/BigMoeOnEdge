import Foundation

/// What a tried value does (`POST /api/plan/try`): the plan it makes, and what changes against the
/// plan it was tried on, in the server's words. Nothing is measured or kept by asking.
public struct PlanTry: Equatable, Sendable {
    public struct Moved: Equatable, Sendable {
        public let knob: String
        public let label: String
        public let before: String
        public let after: String
    }

    /// One thing the change does: `speed` (with the two rates), `memory`, `quality` or `moved`; the
    /// tone only picks a colour.
    public struct Effect: Equatable, Sendable {
        public let code: String
        public let tone: String
        public let text: String
        public let before: Double?
        public let after: Double?
        public let moved: [Moved]
    }

    public let plan: PlanResult
    public let effects: [Effect]

    public init(_ j: JSON) {
        plan = PlanResult(j)
        effects = (j["effects"].array ?? []).map { e in
            Effect(code: e["code"].string(or: ""), tone: e["tone"].string(or: ""), text: e["text"].string(or: ""),
                   before: e["before"].double, after: e["after"].double,
                   moved: (e["moved"].array ?? []).map {
                       Moved(knob: $0["knob"].string(or: ""), label: $0["label"].string(or: ""),
                             before: $0["before"].display, after: $0["after"].display)
                   })
        }
    }

    /// The worst tone among the effects: what the answer as a whole is coloured by.
    public var tone: String {
        let tones = Set(effects.map(\.tone))
        return tones.contains("err") ? "err" : tones.contains("warn") ? "warn" : tones.contains("ok") ? "ok" : ""
    }
}

/// One run this server started (`GET /api/runs`), newest first: the model, whether the plan set it
/// up, the speed it was expected at against the speed it wrote at.
public struct RunEntry: Equatable, Sendable, Identifiable {
    public struct Changed: Equatable, Sendable {
        public let key: String
        public let label: String
        public let valueText: String
    }

    public let model: String
    public let started: Date
    public let auto: Bool
    public let predictedTokS: Double?
    public let measuredTokS: Double
    public let changed: [Changed]

    public var id: String { "\(started.timeIntervalSince1970)/\(model)" }

    init(_ j: JSON) {
        model = j["model"].string(or: "")
        started = Date(timeIntervalSince1970: j["started"].double(or: 0))
        auto = j["auto"].bool(or: false)
        predictedTokS = j["predicted_tok_s"].double.flatMap { $0 > 0 ? $0 : nil }
        measuredTokS = j["measured_tok_s"].double(or: 0)
        changed = (j["changed"].array ?? []).map {
            Changed(key: $0["key"].string(or: ""), label: $0["label"].string(or: ""), valueText: $0["value_text"].string(or: ""))
        }
    }

    public static func parse(_ j: JSON) -> [RunEntry] { (j["runs"].array ?? []).map(RunEntry.init) }

    /// The measured rate over the expected one, nil while either is missing: the badge beside it.
    public var pace: Double? {
        guard let p = predictedTokS, measuredTokS > 0 else { return nil }
        return measuredTokS / p
    }
}

extension APIClient {
    /// The plan these values would make, priced on the facts the last plan measured; `.null` gives
    /// a key back to the plan. Nothing is stored.
    public func tryPlan(_ values: [String: JSON]) async throws -> PlanTry {
        PlanTry(try await send("POST", "/api/plan/try", ["values": .object(values)], timeout: Self.slow))
    }

    public func runs() async throws -> [RunEntry] { RunEntry.parse(try await get("/api/runs", timeout: Self.quick)) }
}
