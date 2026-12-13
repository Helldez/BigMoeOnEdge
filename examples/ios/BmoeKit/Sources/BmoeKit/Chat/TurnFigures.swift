import Foundation

/// The figures of a finished answer, from the turn's own summary (the server's `done` event), in
/// the words every UI uses for the same quantity (docs/screens.md, "The figures of an answer"): one
/// quiet line under the answer, tg and pp, which opens to each figure with what it measures. Only
/// one figure is a set of percentages, and it adds up to 100: where each token's time went. What was
/// found in memory is another quantity, so it is said as a count ("72 of every 100 parts"), never
/// as a percentage beside the time shares a person would try to add up. The web UI's
/// `ui/src/lib/turnMetrics.ts`, word for word.
public struct TurnSummary: Equatable, Sendable {
    public let tokS: Double
    public let prefillTps: Double
    public let prefillS: Double
    public let nPrompt: Int
    public let nPast: Int
    public let cacheHitPct: Double
    /// Seconds per token computing, waiting for the disk and managing the cache.
    public let computeSTok: Double
    public let flashWaitSTok: Double
    public let mgmtSTok: Double
    public let cancelled: Bool
    public let mtpDecodes: Int64
    public let mtpDrafted: Int64
    public let mtpAccepted: Int64

    public init(_ o: JSON) {
        tokS = o["tok_s"].double(or: 0)
        prefillTps = o["prefill_tps"].double(or: 0)
        prefillS = o["prefill_s"].double(or: 0)
        nPrompt = o["n_prompt"].int(or: 0)
        nPast = o["n_past"].int(or: -1)
        cacheHitPct = o["cache_hit_pct"].double(or: -1)
        computeSTok = o["compute_s_tok"].double(or: 0)
        flashWaitSTok = o["flash_wait_s_tok"].double(or: 0)
        mgmtSTok = o["mgmt_s_tok"].double(or: 0)
        cancelled = o["cancelled"].bool(or: false)
        mtpDecodes = o["mtp_decodes"].int64(or: 0)
        mtpDrafted = o["mtp_drafted"].int64(or: 0)
        mtpAccepted = o["mtp_accepted"].int64(or: 0)
    }

    /// How fast the prompt was read: the server's rate, or the tokens over the seconds; 0 unknown.
    public var promptTokS: Double {
        if prefillTps > 0 { return prefillTps }
        return nPrompt > 0 && prefillS > 0 ? Double(nPrompt) / prefillS : 0
    }
}

public struct TurnFigure: Equatable, Sendable, Identifiable {
    public enum ID: String, Sendable { case speed, time, cache, prompt, context, drafts, stopped }
    public let id: ID
    public let label: String
    public let value: String
    /// What the figure measures, in plain words: shown when the person opens the figures.
    public let hint: String

    /// Longer than this, a value goes on its own line under its label, left-aligned, rather than
    /// wrapping as a ragged column beside it (the rule of every UI of this project).
    public static let besideLabelMax = 24

    /// Whether the value is shown under its label instead of at the right of it.
    public var valueOnOwnLine: Bool { Self.valueOnOwnLine(value) }
    public static func valueOnOwnLine(_ value: String) -> Bool { value.count > besideLabelMax }
}

/// One part of a token's time, as a whole percentage.
public struct TimeShare: Equatable, Sendable {
    public enum Key: String, Sendable { case compute, disk, mgmt, other }
    public let key: Key
    public let pct: Int

    /// The part in the figure's words: "computing 70%".
    public var text: String {
        switch key {
        case .compute: return Words.t("figure.time.compute", ["pct": pct])
        case .disk: return Words.t("figure.time.disk", ["pct": pct])
        case .mgmt: return Words.t("figure.time.mgmt", ["pct": pct])
        case .other: return Words.t("figure.time.other", ["pct": pct])
        }
    }
}

public enum TurnFigures {
    /// The line under a finished answer: `tg 12.4 tok/s · pp 140 tok/s`, pp left out when unknown.
    public static func line(_ s: TurnSummary) -> String {
        var parts = ["tg " + Words.t("figure.rate", ["rate": fixed(s.tokS, 1)])]
        let pp = s.promptTokS
        if pp > 0 { parts.append("pp " + Words.t("figure.rate", ["rate": fixed(pp, 0)])) }
        return parts.joined(separator: ", ")
    }

    /// The same place while an answer streams: the rate the engine writes at now.
    public static func liveLine(rate: Double) -> String { "tg " + Words.t("figure.rate", ["rate": fixed(rate, 1)]) }

    /// Whole percentages of `values` that add up to exactly 100 (largest remainder), in their
    /// order; all zeros when they sum to nothing. Ties go to the earlier part (the web's stable sort;
    /// Swift's sort is not stable, so the index breaks the tie). ui/src/lib/parity.json holds the cases.
    public static func wholeShares(_ values: [Double]) -> [Int] {
        let clean = values.map { $0.isFinite && $0 > 0 ? $0 : 0 }
        let total = clean.reduce(0, +)
        guard total > 0 else { return clean.map { _ in 0 } }
        let exact = clean.map { 100 * $0 / total }
        var pct = exact.map { Int($0.rounded(.down)) }
        var left = 100 - pct.reduce(0, +)
        let order = exact.indices.sorted { a, b in
            let ra = exact[a] - exact[a].rounded(.down), rb = exact[b] - exact[b].rounded(.down)
            return ra != rb ? ra > rb : a < b
        }
        for i in order where left > 0 {
            pct[i] += 1
            left -= 1
        }
        return pct
    }

    /// Where each token's time went: computing, waiting for the disk, managing the cache, and what
    /// no measured term claims, adding up to 100; parts that round to nothing left out. Empty
    /// without a rate.
    public static func timeShares(_ s: TurnSummary) -> [TimeShare] {
        guard s.tokS > 0 else { return [] }
        let wall = 1 / s.tokS
        let compute = max(0, s.computeSTok), disk = max(0, s.flashWaitSTok), mgmt = max(0, s.mgmtSTok)
        let other = max(0, wall - compute - disk - mgmt)
        let keys: [TimeShare.Key] = [.compute, .disk, .mgmt, .other]
        let pct = wholeShares([compute, disk, mgmt, other])
        return zip(keys, pct).map { TimeShare(key: $0, pct: $1) }.filter { $0.pct > 0 }
    }

    /// Every figure of the turn, in order, each only when the turn measured it.
    public static func figures(_ s: TurnSummary, nCtx: Int, expectedTokS: Double?) -> [TurnFigure] {
        var out: [TurnFigure] = []
        let expected = expectedTokS.flatMap { $0 > 0 ? Words.t("figure.speed.expected", ["rate": fixed($0, 1)]) : nil } ?? ""
        out.append(TurnFigure(id: .speed, label: Words.t("figure.speed"),
                              value: Words.t("figure.rate", ["rate": fixed(s.tokS, 1)]) + expected, hint: Words.t("figure.speed.hint")))
        let shares = timeShares(s)
        if !shares.isEmpty {
            out.append(TurnFigure(id: .time, label: Words.t("figure.time"), value: shares.map(\.text).joined(separator: ", "),
                                  hint: Words.t("figure.time.hint")))
        }
        if s.cacheHitPct >= 0 {
            out.append(TurnFigure(id: .cache, label: Words.t("figure.cache"),
                                  value: Words.t("figure.cache.value", ["n": Int(s.cacheHitPct.rounded())]),
                                  hint: Words.t("figure.cache.hint")))
        }
        if s.prefillS > 0 {
            out.append(TurnFigure(id: .prompt, label: Words.t("figure.prompt"),
                                  value: Words.t("figure.prompt.value", ["rate": fixed(s.promptTokS, 1), "n": max(0, s.nPrompt),
                                                                         "s": fixed(s.prefillS, 1)]),
                                  hint: Words.t("figure.prompt.hint")))
        }
        if s.nPast >= 0, nCtx > 0 {
            out.append(TurnFigure(id: .context, label: Words.t("figure.context"),
                                  value: Words.t("figure.context.value", ["used": grouped(s.nPast), "total": grouped(nCtx)]),
                                  hint: Words.t("figure.context.hint")))
        }
        if s.mtpDecodes > 0, s.mtpDrafted > 0 {
            out.append(TurnFigure(id: .drafts, label: Words.t("figure.drafts"),
                                  value: Words.t("figure.drafts.value", ["kept": s.mtpAccepted, "drafted": s.mtpDrafted]),
                                  hint: Words.t("figure.drafts.hint")))
        }
        if s.cancelled {
            out.append(TurnFigure(id: .stopped, label: Words.t("figure.stopped"), value: "", hint: Words.t("figure.stopped.hint")))
        }
        return out
    }

    /// Fixed decimals with a point, whatever the device's locale: the web UI's `toFixed`, which
    /// rounds a half up (1.25 to "1.3") where printf would round it to even.
    public static func fixed(_ v: Double, _ digits: Int) -> String {
        guard v.isFinite else { return "-" }
        let scale = pow(10, Double(digits))
        let r = (v * scale).rounded(.toNearestOrAwayFromZero) / scale
        return String(format: "%.\(digits)f", locale: Locale(identifier: "en_US_POSIX"), r)
    }

    /// Thousands grouped with commas, as the web UI's `toLocaleString('en')`.
    public static func grouped(_ n: Int) -> String {
        let f = NumberFormatter()
        f.locale = Locale(identifier: "en_US")
        f.numberStyle = .decimal
        return f.string(from: NSNumber(value: n)) ?? String(n)
    }
}

/// The few plain words beside the logo (docs/design.md, "The seal"): what the engine is doing,
/// taken from its state, never a figure. Said by an empty conversation's welcome, and by the status
/// line while the engine is not ready; the web UI's welcome chip and Android's are the same rules.
public enum StatusWords {
    public struct Input: Sendable {
        public var reachable: Bool
        /// The engine's state, nil before the first one arrives.
        public var engine: EngineState?

        public init(reachable: Bool, engine: EngineState?) {
            self.reachable = reachable
            self.engine = engine
        }
    }

    /// Working: the logo breathes. Alert: the words take the warning's colour.
    public enum Mood: Sendable { case idle, busy, alert, sleep }

    /// A model ready to answer: the promise that nothing leaves the phone.
    public static var greeting: String { Words.t("buddy.hello") }

    /// A measurement asked for on Machine, which loads nothing after.
    public static var measuringPlan: String { Words.t("status.measuring.long") }

    /// What a Stop ended: a load (an auto load's measurement included) or a measurement on its own.
    public enum Stopped: Sendable, Equatable { case load, measure }

    /// What a Stop ended, said like a failed load but not as an error (web `status.stopped.*`).
    public static func stopped(_ what: Stopped) -> String {
        switch what {
        case .load: return Words.t("status.stopped.load")
        case .measure: return Words.t("status.stopped.measure")
        }
    }

    public static func say(_ i: Input) -> (text: String, mood: Mood) {
        guard i.reachable else { return (Words.t("buddy.unreachable"), .sleep) }
        guard let state = i.engine else { return (Words.t("buddy.waking"), .busy) }
        switch state {
        case .planning: return (Words.t("buddy.measuring"), .busy)
        case .loading: return (Words.t("buddy.loading"), .busy)
        case .error: return (Words.t("buddy.error"), .alert)
        case .empty: return (Words.t("buddy.noModel"), .sleep)
        case .ready: return (greeting, .idle)
        }
    }
}
