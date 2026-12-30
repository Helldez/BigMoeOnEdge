import Foundation

/// One per-token metrics record the server keeps (`GET /api/metrics/records`): one CSV per loaded
/// model, written by the server while recording is on, in the shape `MetricsFile` reads.
public struct MetricsRecord: Equatable, Sendable, Identifiable {
    public let name: String
    public let bytes: Int64
    public let modified: Date
    /// The file being written now, by the model loaded.
    public let current: Bool

    public var id: String { name }

    public init(name: String, bytes: Int64, modified: Date, current: Bool) {
        self.name = name
        self.bytes = bytes
        self.modified = modified
        self.current = current
    }

    init(_ j: JSON) {
        name = j["name"].string(or: "")
        bytes = j["bytes"].int64(or: 0)
        modified = Date(timeIntervalSince1970: j["modified"].double(or: 0))
        current = j["current"].bool(or: false)
    }
}

/// Whether the server records, and the records it holds, newest first.
public struct MetricsRecords: Equatable, Sendable {
    public var recording: Bool
    public var records: [MetricsRecord]

    public static let empty = MetricsRecords(recording: false, records: [])

    public init(recording: Bool, records: [MetricsRecord]) {
        self.recording = recording
        self.records = records
    }

    public init(_ j: JSON) {
        recording = j["recording"].bool(or: false)
        records = (j["records"].array ?? []).map(MetricsRecord.init).filter { !$0.name.isEmpty }
    }
}

extension APIClient {
    /// A record's name in a path: the server names them, and only ever plainly, but a name is
    /// escaped like any other path part.
    static func escape(record name: String) -> String {
        name.addingPercentEncoding(withAllowedCharacters: .alphanumerics.union(CharacterSet(charactersIn: "-._"))) ?? name
    }

    public func metricsRecords() async throws -> MetricsRecords {
        MetricsRecords(try await get("/api/metrics/records", timeout: Self.quick))
    }

    /// Recording on or off; the server keeps the choice and answers what it holds now.
    public func setMetricsRecording(_ on: Bool) async throws -> Bool {
        try await send("POST", "/api/metrics/recording", ["on": .bool(on)], timeout: Self.quick)["recording"].bool(or: on)
    }

    /// The record's CSV, whole.
    public func metricsRecord(_ name: String) async throws -> Data {
        try await data("/api/metrics/records/" + Self.escape(record: name), timeout: Self.slow)
    }

    public func deleteMetricsRecord(_ name: String) async throws {
        _ = try await send("DELETE", "/api/metrics/records/" + Self.escape(record: name), nil, timeout: Self.quick)
    }

    /// The last `lines` lines the server logged, oldest first.
    public func logLines(_ lines: Int = 400) async throws -> [String] {
        (try await get("/api/log?lines=\(lines)", timeout: Self.quick)["lines"].array ?? []).compactMap(\.string)
    }

    /// The same lines as one text file, to hand to another app.
    public func logText() async throws -> Data { try await data("/api/log/text", timeout: Self.quick) }
}

/// What a person does with two columns of one record, or one column of two: the arithmetic under
/// the Metrics screen's correlate and compare views. Nothing here draws.
public enum MetricsMath {
    /// Pearson's r over the positions where both series have a value; nil with fewer than three
    /// such positions, or when either is flat (a flat series moves with nothing).
    public static func pearson(_ a: [Double?], _ b: [Double?]) -> Double? {
        let pairs = zip(a, b).compactMap { x, y in x.flatMap { x in y.map { (x, $0) } } }
        guard pairs.count >= 3 else { return nil }
        let n = Double(pairs.count)
        let mx = pairs.reduce(0) { $0 + $1.0 } / n
        let my = pairs.reduce(0) { $0 + $1.1 } / n
        var sxy = 0.0, sxx = 0.0, syy = 0.0
        for (x, y) in pairs {
            sxy += (x - mx) * (y - my)
            sxx += (x - mx) * (x - mx)
            syy += (y - my) * (y - my)
        }
        guard sxx > 0, syy > 0 else { return nil }
        return sxy / (sxx * syy).squareRoot()
    }

    /// How a correlation is said out loud, so the number is not the only cue: the dictionary key.
    public static func strengthKey(_ r: Double) -> String {
        // words-family: metrics.records.r.
        if abs(r) >= 0.8 { return r > 0 ? "metrics.records.r.together" : "metrics.records.r.opposite" }
        if abs(r) >= 0.4 { return r > 0 ? "metrics.records.r.looseTogether" : "metrics.records.r.looseOpposite" }
        return "metrics.records.r.none"
    }

    /// A series squashed to 0...1 over its own range, so two columns of unlike units share a chart
    /// and only their shapes compare; a flat series sits at the middle.
    public static func normalized(_ v: [Double?]) -> [Double?] {
        let known = v.compactMap { $0 }
        guard let lo = known.min(), let hi = known.max() else { return v }
        return v.map { $0.map { hi > lo ? ($0 - lo) / (hi - lo) : 0.5 } }
    }

    /// The columns two records both can chart, in the first one's order: plotting a series against
    /// a blank is not a comparison.
    public static func shared(_ a: MetricsFile, _ b: MetricsFile) -> [String] {
        let other = Set(b.plottable)
        return a.plottable.filter { other.contains($0) }
    }

    /// The preamble keys whose values differ between two records: what to look at first.
    public static func differing(_ a: MetricsFile, _ b: MetricsFile) -> Set<String> {
        Set(Set(a.info.keys).union(b.info.keys).filter { a.info[$0] != b.info[$0] })
    }
}

/// A column of a record in a person's words: the dictionary's label and its one sentence (the
/// web's glossary), the column's own name where the dictionary has none.
public enum MetricColumn {
    // words-family: metrics.column.
    static let head = "metrics.column."

    public static func label(_ name: String) -> String {
        let s = Words.t(head + name)
        return s == head + name ? name : s
    }

    public static func help(_ name: String) -> String? {
        let key = head + name + ".help"
        let s = Words.t(key)
        return s == key ? nil : s
    }
}
