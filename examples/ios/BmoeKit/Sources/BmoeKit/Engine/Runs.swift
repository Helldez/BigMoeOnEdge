import Foundation

/// One run this server started (`GET /api/runs`), newest first: the model, whether the plan set it
/// up, the speed it was expected at against the speed it wrote at, and what loading it again takes:
/// its server id (`runID`, "" from an older server), whether it is the run the loaded model is
/// (`current`) and whether its model's file is still there (`loadable`).
public struct RunEntry: Equatable, Sendable, Identifiable {
    public struct Changed: Equatable, Sendable {
        public let key: String
        public let label: String
        public let valueText: String
    }

    public struct Setting: Equatable, Sendable {
        public let key: String
        public let label: String
        public let valueText: String
        public let defaultText: String
        public let source: String
    }

    public let model: String
    public let started: Date
    public let auto: Bool
    public let predictedTokS: Double?
    public let measuredTokS: Double
    public let changed: [Changed]
    public let runID: String
    public let current: Bool
    public let loadable: Bool
    public let sentence: String
    public let tokens: Int
    public let cacheHitPct: Double?
    public let nonDefault: [Setting]?

    public var id: String { runID.isEmpty ? "\(started.timeIntervalSince1970)/\(model)" : runID }

    /// A setting's value in a list, as the web UI's `shortValue`: a long one (a plan's tensor placement) cut short.
    public static func shortValue(_ text: String, max: Int = 120) -> String {
        text.count > max ? text.prefix(max - 1) + "…" : text
    }

    /// Every setting to show in Details: `non_default` when sent by the server, else `changed` as user-set.
    public var effectiveSettings: [Setting] {
        nonDefault ?? changed.map { Setting(key: $0.key, label: $0.label, valueText: $0.valueText, defaultText: "", source: "user") }
    }

    init(_ j: JSON) {
        model = j["model"].string(or: "")
        started = Date(timeIntervalSince1970: j["started"].double(or: 0))
        auto = j["auto"].bool(or: false)
        predictedTokS = j["predicted_tok_s"].double.flatMap { $0 > 0 ? $0 : nil }
        measuredTokS = j["measured_tok_s"].double(or: 0)
        changed = (j["changed"].array ?? []).map {
            Changed(key: $0["key"].string(or: ""), label: $0["label"].string(or: ""), valueText: $0["value_text"].string(or: ""))
        }
        runID = j["id"].string(or: "")
        current = j["current"].bool(or: false)
        loadable = j["loadable"].bool(or: false)
        sentence = j["sentence"].string(or: "")
        tokens = j["tokens"].int(or: 0)
        cacheHitPct = j["cache_hit_pct"].double.flatMap { $0 >= 0 ? $0 : nil }
        nonDefault = j["non_default"].array?.map {
            Setting(key: $0["key"].string(or: ""), label: $0["label"].string(or: ""),
                    valueText: $0["value_text"].string(or: ""), defaultText: $0["default_text"].string(or: ""),
                    source: $0["source"].string(or: ""))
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
    public func runs() async throws -> [RunEntry] { RunEntry.parse(try await get("/api/runs", timeout: Self.quick)) }

    /// Load a run again as it was: its settings and the plan it opened on, measuring nothing. Answers
    /// once the load is under way, as `load` does.
    public func loadRun(id: String) async throws {
        _ = try await send("POST", "/api/runs/load", ["id": .string(id)], timeout: Self.slow)
    }

    /// The person read what came of the last load (`ServerInfo.lastLoad`): it is not said again.
    public func dismissLastLoad() async throws {
        _ = try await send("POST", "/api/last-load/dismiss", nil, timeout: Self.quick)
    }
}
