import Foundation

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
    public func runs() async throws -> [RunEntry] { RunEntry.parse(try await get("/api/runs", timeout: Self.quick)) }
}
