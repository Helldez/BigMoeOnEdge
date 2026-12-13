import Foundation

/// "For this phone" (docs/screens.md, "Models"): the catalog's models and the ones the server
/// discovered, each set against this device by the server's check, as a list of models to get. The
/// web UI's `ui/src/lib/machine.ts` (`advisorRow`, `hideDominated`, `sortAdvisor` in its balanced
/// order) and its table's filter: the same rules in the same order, so a phone and a computer list
/// the same server's answers alike. Nothing here decides what fits or what is fast: the server does
/// (`verdict.runs_here`, `verdict.good_here`, `estimate.tok_s`); this only orders, merges and leaves
/// out what it said.
public enum Advisor {
    /// A model found at one of the server's sources (`GET /api/discover`): one family per repository,
    /// checked by its id like a catalog entry; its pick for this device is the check's `picked`.
    public struct Found: Equatable, Sendable, Identifiable {
        public let id: String
        public let title: String
        public let quant: String
        public let bytes: Int64
        public let repo: String
        public let revision: String
        /// The shown variant's first file: what `POST /api/hf/add` takes until the check picks one.
        public let name: String
        public let publisher: String
        /// The ids its variants have once added: a family the catalog already holds one of is not offered.
        public let variantIDs: [String]

        public init(id: String, title: String, quant: String, bytes: Int64, repo: String, revision: String,
                    name: String = "", publisher: String = "", variantIDs: [String] = [])
        {
            self.id = id
            self.title = title
            self.quant = quant
            self.bytes = bytes
            self.repo = repo
            self.revision = revision
            self.name = name
            self.publisher = publisher
            self.variantIDs = variantIDs
        }

        /// The families of a `GET /api/discover` answer; none from a server without sources.
        public static func parse(_ j: JSON) -> [Found] {
            (j["models"].array ?? []).compactMap { m in
                guard let id = m["id"].string, !id.isEmpty else { return nil }
                return Found(id: id, title: m["title"].string(or: id), quant: m["quant"].string(or: ""),
                             bytes: m["bytes"].int64(or: 0), repo: m["repo"].string(or: ""),
                             revision: m["revision"].string(or: ""), name: m["name"].string(or: ""),
                             publisher: m["publisher"].string(or: ""),
                             variantIDs: (m["variants"].array ?? []).compactMap { $0["id"].string })
            }
        }

        /// The families the catalog does not already offer, by the family's id or one of its variants'
        /// (an added variant is a catalog entry from then on).
        public static func notIn(_ catalog: [CatalogEntry], _ found: [Found]) -> [Found] {
            let ids = Set(catalog.map(\.id))
            return found.filter { f in !ids.contains(f.id) && !f.variantIDs.contains(where: ids.contains) }
        }

        /// What `POST /api/hf/add` takes for it: the repository at the commit it was found at, and the
        /// variant the check picked for this device (the shown one before the check answers).
        public func addRequest(_ check: ModelCheck?) -> (repo: String, name: String) {
            ("\(repo)/tree/\(revision)", check?.picked?.name ?? name)
        }
    }

    /// One model to choose, as the list shows it: a discovered family as the variant picked here.
    public struct Row: Equatable, Sendable, Identifiable {
        public let id: String
        public let title: String
        public let quant: String
        public let bytes: Int64
        public let check: ModelCheck?
        /// Tokens a second here, priced by the server; nil before a measurement or when not priced.
        public var tokS: Double? { check?.tokS }
        public var params: Double { check?.params ?? 0 }
        /// ok/warn/err from the server's verdict, "" while unknown.
        public var tone: String { check?.tone ?? "" }
        /// The server's word: it runs here at a reader's pace or faster (`verdict.good_here`).
        public var good: Bool { check?.goodHere ?? false }
        public var runs: Bool { check?.runsHere ?? false }
        public var bitsPerWeight: Double { params > 0 ? 8 * Double(bytes) / params : 0 }

        /// `check` is the entry's answer once it came, nil while it is asked or when it failed.
        public init(id: String, title: String, quant: String, bytes: Int64, check: ModelCheck?) {
            let p = check?.picked
            self.id = id
            self.title = p != nil ? (check?.title ?? title) : title
            self.quant = p?.quant ?? (!quant.isEmpty ? quant : check?.quant ?? "")
            self.bytes = p?.bytes ?? bytes
            self.check = check
        }

        /// The name a person reads: the file's name without its quantization and extension.
        public var name: String { ModelName.title(title) }

        /// The second line: quantization, bits a weight (once the header said the parameters), size.
        public var detail: String {
            [quant, params > 0 ? Words.t("advisor.bits", ["n": String(format: "%.1f", bitsPerWeight)]) : "", ByteText.format(bytes)]
                .filter { !$0.isEmpty }.joined(separator: " · ")
        }

        /// The speed as the list says it: "12.3 tok/s", or, checked but not priced, when it will be;
        /// nil while the check is on its way.
        public var speedText: String? {
            if let t = tokS { return Words.t("figure.rate", ["rate": Advisor.rate(t)]) }
            return check != nil ? Words.t("advisor.speed.unmeasured") : nil
        }
    }

    /// A rate as the web UI writes it (`rateText`): one decimal, two significant digits below 0.1.
    public static func rate(_ tokS: Double) -> String {
        guard tokS.isFinite, tokS > 0 else { return "-" }
        return tokS >= 0.1 ? String(format: "%.1f", tokS) : String(format: "%.2g", tokS)
    }

    /// How the fit is said in one word, from the verdict's code and the memory it used.
    public enum Fit: Equatable, Sendable {
        case whole, streams, reads, tooLarge, noDisk, notModel, unknown

        public init(_ c: ModelCheck) {
            switch c.fit {
            case "no_disk": self = .noDisk
            case "not_a_model": self = .notModel
            default:
                if c.budget <= 0 || c.bytes <= 0 { self = .unknown }
                else if c.fit == "will_not_fit" { self = .tooLarge }
                else if c.bytes <= c.budget { self = .whole }
                else { self = c.fit == "fits" ? .streams : .reads }
            }
        }

        public var word: String {
            switch self {
            case .whole: return Words.t("advisor.fit.whole")
            case .streams: return Words.t("advisor.fit.streams")
            case .reads: return Words.t("advisor.fit.reads")
            case .tooLarge: return Words.t("advisor.fit.tooLarge")
            case .noDisk: return Words.t("advisor.fit.noDisk")
            case .notModel: return Words.t("advisor.fit.notModel")
            case .unknown: return Words.t("advisor.fit.unknown")
            }
        }
    }

    /// The lines the detail of a row says under the server's sentence: the size in words, what the
    /// price covers, how this device's own answers set it, and whether it is a kept one.
    public static func notes(_ c: ModelCheck) -> [String] {
        var out = [c.sizeText, c.scopeText].filter { !$0.isEmpty }
        if let k = c.calibration, let planned = c.plannedTokS {
            out.append(Words.t("advisor.calibrated", ["share": Int((100 * k).rounded()), "planned": rate(planned)]))
        }
        if c.kept { out.append(Words.t("advisor.kept")) }
        return out
    }

    private static func toneRank(_ t: String) -> Int { t == "ok" ? 0 : t == "warn" ? 1 : t == "err" ? 3 : 2 }

    /// Negative when `a` goes first: what runs here first; then the models the server says are good
    /// here, the largest first (more parameters, then more bits each); then the rest by speed.
    /// Before the device is measured no speed is known: the smaller first, a quick first run.
    static func balanced(_ a: Row, _ b: Row) -> Double {
        let quality = { b.params - a.params != 0 ? b.params - a.params : b.bitsPerWeight - a.bitsPerWeight }
        let speed = { (b.tokS ?? -1) - (a.tokS ?? -1) }
        let t = toneRank(a.tone) - toneRank(b.tone)
        if t != 0 { return Double(t) }
        if a.good != b.good { return a.good ? -1 : 1 }
        if a.tokS == nil, b.tokS == nil { return Double(a.bytes - b.bytes) }
        if a.good { return quality() }
        let s = speed()
        return s != 0 ? s : quality()
    }

    /// The balanced order, ties kept in the order given.
    public static func sorted(_ rows: [Row]) -> [Row] {
        rows.enumerated().sorted { x, y in
            let c = balanced(x.element, y.element)
            return c != 0 ? c < 0 : x.offset < y.offset
        }.map(\.element)
    }

    /// The rows left out of a list of models to choose from. One model is one choice, however many
    /// entries offer it (the catalog's and a publisher's, or two quantizations): the one the order
    /// puts first stays, in its place. Then a row goes when a row that runs here is as fast, as
    /// large and as many bits a weight, and more on one of them; only rows whose speed and size are
    /// both known are compared, so nothing is hidden before the device is measured.
    public static func hideDominated(_ rows: [Row]) -> [Row] {
        var groups: [String: [Int]] = [:]
        for (i, r) in rows.enumerated() { groups[ModelName.key(r.title), default: []].append(i) }
        let kept = Set(groups.values.compactMap { g in
            g.enumerated().sorted { x, y in
                let c = balanced(rows[x.element], rows[y.element])
                return c != 0 ? c < 0 : x.offset < y.offset
            }.first?.element
        })
        let unique = rows.indices.filter(kept.contains).map { rows[$0] }
        let known = { (r: Row) in (r.tokS ?? 0) > 0 && r.params > 0 }
        let beats = { (s: Row, r: Row) -> Bool in
            let st = s.tokS ?? 0, rt = r.tokS ?? 0
            return st >= rt && s.params >= r.params && s.bitsPerWeight >= r.bitsPerWeight
                && (st > rt || s.params > r.params || s.bitsPerWeight > r.bitsPerWeight)
        }
        return unique.enumerated().filter { i, r in
            !known(r) || !unique.enumerated().contains { j, s in j != i && known(s) && s.runs && beats(s, r) }
        }.map(\.element)
    }

    /// The ones shown first: good here once the device is priced (fit, at a reader's pace), only the
    /// fit before; a row not checked yet stays, so the list fills in as answers come.
    public static func suits(_ rows: [Row]) -> [Row] {
        let priced = rows.contains { ($0.tokS ?? 0) > 0 }
        return rows.filter { r in r.check == nil || (priced ? r.good : r.runs) }
    }

    /// The list a person sees: models the server does not offer here, duplicates and dominated rows
    /// out, in the balanced order (`all`), and the ones shown before "Show more" (`good`).
    public static func list(_ rows: [Row]) -> (all: [Row], good: [Row]) {
        let all = sorted(hideDominated(rows.filter { $0.check?.offered != false }))
        return (all, suits(all))
    }
}

/// A model as a person names it, from the file it was loaded from: no `.gguf`, no quantization tag,
/// no shard suffix, the dashes and underscores read as spaces. "Qwen3-30B-A3B-Q4_K_M.gguf" is
/// "Qwen3 30B A3B". The web UI's `ui/src/lib/modelName.ts`.
public enum ModelName {
    // A quantization tag as llama.cpp and the hubs write them, optionally behind "UD-" or "i1-".
    private static let quant = #"[-_.](?:UD-|i1-)?(?:I?Q\d+(?:_[A-Z0-9]+)*|TQ\d_\d|F16|F32|BF16|MXFP\d|NVFP\d)$"#
    private static let shard = #"-\d{5}-of-\d{5}$"#

    public static func title(_ file: String) -> String {
        var s = file.replacingOccurrences(of: #"^.*[\\/]"#, with: "", options: .regularExpression)
        s = s.replacingOccurrences(of: #"\.gguf$"#, with: "", options: [.regularExpression, .caseInsensitive])
        s = s.replacingOccurrences(of: shard, with: "", options: [.regularExpression, .caseInsensitive])
        for _ in 0..<2 {
            s = s.replacingOccurrences(of: quant, with: "", options: [.regularExpression, .caseInsensitive])
        }
        let out = s.replacingOccurrences(of: "[-_]+", with: " ", options: .regularExpression)
            .trimmingCharacters(in: .whitespaces)
        return out.isEmpty ? file : out
    }

    /// A model's name as two entries for it agree on, its quantization off: "Qwen4-35B-A3B" and
    /// "Qwen4-35B-A3B-Q8_0.gguf" are one model.
    public static func key(_ title: String) -> String {
        self.title(title).lowercased().replacingOccurrences(of: "[^a-z0-9.]+", with: "", options: .regularExpression)
    }
}
