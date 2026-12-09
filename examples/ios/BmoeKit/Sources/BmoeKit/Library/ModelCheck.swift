import Foundation

/// `POST /api/models/inspect`: the server's check of a catalog entry against this device, before
/// its download (docs/server-api.md, "Models"), as a first run holds it: asked when a model is
/// picked, kept for the visit, shown as the server worded it. No threshold and no wording of the
/// verdict lives here: the sentence and its tone are the server's. The web UI's
/// `ui/src/lib/modelCheck.ts`.
public struct ModelCheck: Equatable, Sendable {
    /// False when the storage cannot take the download, or the file is not a model.
    public let downloadable: Bool
    /// The answer in one sentence with no engine term; "" from an older server.
    public let summary: String
    /// The tone it is said in: `ok`, `warn`, `err`, or "" where nothing is claimed.
    public let tone: String
    /// The engine's own line and its two sentences, for whoever asks how it was checked.
    public let headline: String
    public let disk: String
    public let memory: String
    public let mode: String
    /// It can be downloaded and runs here (fits, or runs whole from its file).
    public let runsHere: Bool
    /// It runs here at a reader's pace or faster, by the server's estimate (false before a measurement).
    public let goodHere: Bool
    /// A list offers it here (`verdict.offered`): false for too few bits a weight, or a dense model
    /// past memory (docs/server-api.md). True from an older server.
    public let offered: Bool
    /// The verdict's code: `fits`, `no_streaming`, `will_not_fit`, `no_disk`, `not_a_model`, ...
    public let fit: String
    /// The tokens a second the plan's rules price it at here (`estimate.tok_s`), set right by this
    /// device's timed answers where it has any; nil before this device was measured.
    public let tokS: Double?
    /// The rules' own price before that correction (`estimate.planned_tok_s`), and the factor that
    /// was applied (`estimate.calibration`); nil where no answer was timed.
    public let plannedTokS: Double?
    public let calibration: Double?
    /// The estimate is the last priced one, kept from before a restart (`estimate.kept`).
    public let kept: Bool
    /// The server's words for what the price covers (`estimate.scope_text`), "" when it says none.
    public let scopeText: String
    /// The parameters and bits a weight in words (`model.size_text`), "" from an older server.
    public let sizeText: String
    /// Its parameter count, 0 when the header does not say.
    public let params: Double
    /// The checked file's name, quantization and size: for a discovered family, the variant picked
    /// for this device.
    public let title: String
    public let quant: String
    public let bytes: Int64
    /// The memory the verdict used: what is free, plus what the loaded model gives back.
    public let budget: Int64
    /// A discovered family's pick for this device (`picked`): the entry to add and download.
    public let picked: Picked?

    public struct Picked: Equatable, Sendable {
        public let id: String
        public let name: String
        public let quant: String
        public let bytes: Int64
    }

    public init(_ j: JSON) {
        let v = j["verdict"]
        runsHere = v["runs_here"].bool(or: false)
        goodHere = v["good_here"].bool(or: false)
        offered = v["offered"].bool(or: true)
        fit = v["fit"].string(or: "")
        let est = j["estimate"]
        tokS = est["tok_s"].double.flatMap { $0 > 0 ? $0 : nil }
        plannedTokS = est["planned_tok_s"].double.flatMap { $0 > 0 ? $0 : nil }
        calibration = est["calibration"].double.flatMap { $0 > 0 ? $0 : nil }
        kept = est["kept"].bool(or: false)
        scopeText = est["scope_text"].string(or: "")
        sizeText = j["model"]["size_text"].string(or: "")
        params = j["model"]["n_params"].double(or: 0)
        title = j["title"].string(or: "")
        quant = j["quant"].string(or: "")
        bytes = j["bytes"].int64(or: 0)
        let m = j["machine"]
        let ifLoaded = m["budget_if_loaded"].int64(or: 0)
        budget = ifLoaded > 0 ? ifLoaded : m["residency_budget"].int64(or: 0)
        let p = j["picked"]
        if let id = p["id"].string, !id.isEmpty {
            picked = Picked(id: id, name: p["name"].string(or: ""), quant: p["quant"].string(or: ""), bytes: p["bytes"].int64(or: 0))
        } else {
            picked = nil
        }
        downloadable = v["downloadable"].bool(or: false)
        summary = v["summary"].string(or: "")
        tone = v["tone"].string(or: "")
        headline = v["headline"].string(or: "")
        disk = v["disk"].string(or: "")
        memory = v["memory"].string(or: "")
        mode = v["mode"].string(or: "")
    }

    /// The sentence to show: the plain one, or the headline of a server that has none.
    public var sentence: String { !summary.isEmpty ? summary : !headline.isEmpty ? headline : mode }
}

/// Where the check of one entry stands.
public enum CheckState: Equatable, Sendable {
    case pending
    case done(ModelCheck)
    case failed(String)

    /// The tone the server said its sentence in; none where it claimed none, or while it is not known.
    public var tone: FitTone {
        if case let .done(c) = self { return FitTone(tone: c.tone) }
        return .none
    }
}

extension Optional where Wrapped == CheckState {
    /// Whether the download may start: not while the check runs (its answer is a second away), and
    /// not when the server said the model cannot be downloaded here. A check that could not be made
    /// refuses nothing: the download has its own checks.
    public var mayDownload: Bool {
        switch self {
        case .none, .some(.pending): return false
        case .some(.failed): return true
        case let .some(.done(c)): return c.downloadable
        }
    }
}

extension FitTone {
    /// From the tone the server names beside its plain sentence; one this app does not know is none.
    public init(tone: String) {
        switch tone {
        case "ok": self = .ok
        case "warn": self = .warn
        case "err": self = .err
        default: self = .none
        }
    }
}
