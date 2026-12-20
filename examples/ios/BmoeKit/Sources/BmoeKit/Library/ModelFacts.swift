import Foundation

/// A model's characteristics, read from its header: the same list before its download (the Hugging
/// Face check) and after, in the Wizard. The web UI's `ModelFactList.svelte`.
public struct ModelFacts: Equatable, Sendable {
    public let arch: String
    public let isMoE: Bool
    public let nExpert: Int
    public let nExpertUsed: Int
    public let nLayer: Int
    public let nMoeLayer: Int
    /// What stays in memory while the experts stream.
    public let residentBytes: Int64
    public let expertBytes: Int64
    public let tokenCycleBytes: Int64
    public let bytes: Int64
    public let files: Int
    /// The experts can stream from the file: only then do the layers and the two sizes say something.
    public let streams: Bool

    /// The plan's `model_facts`; nil when it names no file.
    public init?(plan m: JSON) {
        bytes = m["file_bytes"].int64(or: 0)
        guard bytes > 0 else { return nil }
        arch = m["arch"].string(or: "")
        isMoE = m["is_moe"].bool(or: false)
        nExpert = m["n_expert"].int(or: 0)
        nExpertUsed = m["n_expert_used"].int(or: 0)
        nLayer = m["n_layer"].int(or: 0)
        nMoeLayer = m["n_moe_layer"].int(or: 0)
        residentBytes = m["resident_bytes"].int64(or: m["dense_bytes"].int64(or: 0))
        expertBytes = m["expert_bytes"].int64(or: 0)
        tokenCycleBytes = m["token_cycle_bytes"].int64(or: 0)
        files = 1
        streams = isMoE && expertBytes > 0
    }

    public init(_ f: HFFacts) {
        arch = f.arch
        isMoE = f.isMoE
        nExpert = f.nExpert
        nExpertUsed = f.nExpertUsed
        nLayer = f.nLayer
        nMoeLayer = f.nMoeLayer
        residentBytes = f.denseBytes
        expertBytes = f.expertBytes
        tokenCycleBytes = f.tokenCycleBytes
        bytes = f.bytes
        files = f.files
        streams = f.streamable
    }

    public struct Row: Equatable, Sendable {
        public let name: String
        public let value: String
    }

    /// Each fact's name and value, in the order every UI shows them.
    public func rows(_ size: (Int64) -> String) -> [Row] {
        var out = [
            Row(name: Words.t("hf.fact.arch"), value: arch.isEmpty ? "?" : arch),
            Row(name: Words.t("hf.fact.experts"), value: isMoE ? Words.t("hf.fact.experts.value", ["n": nExpert, "used": nExpertUsed]) : Words.t("hf.fact.dense")),
        ]
        if streams {
            if nLayer > 0 { out.append(Row(name: Words.t("hf.fact.layers"), value: Words.t("hf.fact.layers.value", ["n": nLayer, "moe": nMoeLayer]))) }
            out.append(Row(name: Words.t("hf.fact.resident"), value: size(residentBytes)))
            out.append(Row(name: Words.t("hf.fact.flash"), value: Words.t("hf.fact.flash.value", ["size": size(expertBytes), "token": size(tokenCycleBytes)])))
        }
        out.append(Row(name: Words.t("hf.fact.disk"), value: files > 1 ? Words.t("hf.fact.disk.files", ["size": size(bytes), "n": files]) : size(bytes)))
        return out
    }
}
