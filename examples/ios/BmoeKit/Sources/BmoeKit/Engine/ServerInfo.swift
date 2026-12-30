import Foundation

/// The loaded session, as `GET /api/info` describes it.
public struct ModelInfo: Equatable, Sendable {
    public let name: String
    public let path: String
    public let arch: String
    public let nCtx: Int
    public let nExpertUsed: Int
    /// How thinking is switched: `template`, `prefill` or `none`.
    public let thinkControl: String
    public let loadSeconds: Double
    /// Whether experts stream from flash; off, the engine is plain llama.cpp on mmap.
    public let streaming: Bool
    /// Whether the model reads images: its projector is loaded beside it. Without it a message
    /// with images is refused (`no_vision`).
    public let vision: Bool
    /// What a CPU figure is read against: the session's compute threads, and every busy thread.
    public let computeThreads: Int
    public let busyThreads: Int
    /// The session's context against what a client of the server sends; nil from a server that
    /// does not say.
    public let ctxAdvice: CtxAdvice?

    /// `ctx_advice`: what a coding agent's first request needs, whether the context is short of
    /// it, the parameter that raises it, whether a request was refused for it since the load, and
    /// whether to warn (short, and served on the network or refused). The app names neither the
    /// number nor the key.
    public struct CtxAdvice: Equatable, Sendable {
        public let recommended: Int
        public let short: Bool
        public let param: String
        public let warn: Bool
        public let refused: Bool
    }

    public init?(_ j: JSON) {
        guard j.object != nil else { return nil }
        name = j["name"].string(or: "")
        path = j["path"].string(or: "")
        arch = j["arch"].string(or: "")
        nCtx = j["n_ctx"].int(or: 0)
        nExpertUsed = j["n_expert_used"].int(or: 0)
        thinkControl = j["think_ctl"].string(or: "template")
        loadSeconds = j["load_s"].double(or: 0)
        streaming = j["streaming"].bool(or: false)
        vision = j["vision"].bool(or: false)
        computeThreads = j["compute_threads"].int(or: 0)
        busyThreads = j["busy_threads"].int(or: 0)
        let a = j["ctx_advice"]
        if let rec = a["recommended"].int, let param = a["param"].string, !param.isEmpty {
            ctxAdvice = CtxAdvice(recommended: rec, short: a["short"].bool(or: false), param: param,
                                  warn: a["warn"].bool(or: false), refused: a["refused"].bool(or: false))
        } else {
            ctxAdvice = nil
        }
    }

    /// The name a person reads over an answer: the file's, without `.gguf` or a shard's
    /// `-00001-of-00003` (the Android app's `ModelInfo.label`).
    public var label: String {
        var s = name.hasSuffix(".gguf") ? String(name.dropLast(5)) : name
        if let r = s.range(of: #"-\d{5}-of-\d{5}$"#, options: .regularExpression) { s.removeSubrange(r) }
        return s.isEmpty ? name : s
    }
}

/// What the screens say about the loaded session's context against what a client of the server
/// sends (docs/screens.md, "The status line"): the figures and the setting all come from the
/// server, the setting's name from the parameter table.
public struct ContextAdvice: Equatable, Sendable {
    /// The loaded session's context, in tokens.
    public let nCtx: Int
    /// What a coding agent's first request needs, with room for its answer.
    public let recommended: Int
    /// The context is below the recommendation: a client like that is refused.
    public let short: Bool
    /// A request was refused for the context since the load: the warning says so.
    public let refused: Bool
    /// Short, and the server serves the network or has refused a request: the status line warns.
    public let warn: Bool
    /// Which warning a dismissal is for: another model, another context or a first refusal brings
    /// it back.
    public let dismissKey: String
    /// The parameter that raises it, for a link to its row in Settings.
    public let key: String
    /// That parameter as the table labels it.
    public let label: String

    /// The advice for `model`, or nil without a model or without the server's advice.
    public init?(model: ModelInfo?, params: [ParamSpec]) {
        guard let model, let a = model.ctxAdvice else { return nil }
        nCtx = model.nCtx
        recommended = a.recommended
        short = a.short
        refused = a.refused
        warn = a.warn
        dismissKey = "\(model.path)\n\(model.nCtx)" + (a.refused ? "\nrefused" : "")
        key = a.param
        label = params.first { $0.key == a.param }?.label ?? a.param
    }

    /// The warning: what happened or what will, then the figures (the web UI's words).
    public var warning: String {
        let cost = "Raising it takes memory from the expert cache."
        return refused
            ? "A request was refused: it did not fit the context of \(nCtx) tokens. Coding agents need \(recommended). \(cost)"
            : "Coding agents need a larger context: \(recommended) tokens, this model has \(nCtx). \(cost)"
    }

    /// What a chat says when the conversation filled the context.
    public var fullText: String {
        "This conversation fills the model's context of \(nCtx) tokens. Start a new chat, or raise \(label) and "
            + "reload the model"
            + (short ? " (\(recommended) tokens fits a coding agent's first request; it takes memory from the expert cache)." : ".")
    }
}

/// What the engine is doing (docs/screens.md, "The status line").
public enum EngineState: String, Sendable {
    case empty, planning, loading, ready, error
}

/// A load that did not open the model (`last_load` in `GET /api/info`): it failed, with why, or the
/// engine itself stopped while it ran, which the next start says. `model` is the file name. Kept by
/// the server until the next load or a dismissal (`POST /api/last-load/dismiss`).
public struct LastLoad: Equatable, Sendable {
    public let model: String
    public let outcome: String
    public let message: String

    public init?(_ j: JSON) {
        guard j.object != nil else { return nil }
        model = j["model"].string(or: "")
        outcome = j["outcome"].string(or: "")
        message = j["message"].string(or: "")
        if model.isEmpty { return nil }
    }

    public var endedEngine: Bool { outcome == "ended_engine" }

    /// In the words every UI says it with (the web UI's `lastLoadText`).
    public var text: String {
        let name = ModelName.title(model).isEmpty ? model : ModelName.title(model)
        if endedEngine { return Words.t("lastLoad.ended", ["model": name]) }
        return message.isEmpty ? Words.t("lastLoad.failedPlain", ["model": name])
            : Words.t("lastLoad.failed", ["model": name, "why": message])
    }
}

/// `GET /api/info`, and every `state` event.
public struct ServerInfo: Equatable, Sendable {
    public let version: String
    public let plannerAvailable: Bool
    public let state: EngineState
    public let error: String
    public let model: ModelInfo?
    public let generating: Bool
    public let ramTotalMiB: Int64
    public let ramAvailableMiB: Int64
    public let cpuThreads: Int
    /// While planning or loading: the seconds since that load began; nil from an older server.
    public let loadElapsedSeconds: Double?
    /// What came of the last load that did not open the model; nil for none, and from an older server.
    public let lastLoad: LastLoad?

    public init(_ j: JSON) {
        version = j["version"].string(or: "")
        plannerAvailable = j["planner_available"].bool(or: false)
        state = EngineState(rawValue: j["state"].string(or: "empty")) ?? .empty
        error = j["error"].string(or: "")
        model = ModelInfo(j["model"])
        generating = j["generating"].bool(or: false)
        ramTotalMiB = j["host"]["ram_total_mib"].int64(or: 0)
        ramAvailableMiB = j["host"]["ram_available_mib"].int64(or: 0)
        cpuThreads = j["host"]["cpu_threads"].int(or: 0)
        loadElapsedSeconds = j["load_elapsed_s"].double
        lastLoad = LastLoad(j["last_load"])
    }

    public var ready: Bool { state == .ready && model != nil }
    public var busyLoading: Bool { state == .loading || state == .planning }
}
