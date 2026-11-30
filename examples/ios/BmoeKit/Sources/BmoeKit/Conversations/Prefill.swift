import Foundation

/// How far a round's prompt is read (the server's `prefill` event, docs/server-api.md): `processed`
/// reaches `total - cached`. Live only, until the answer's first piece; drawn as a bar beside the
/// working logo, never as a figure (the web UI's `prefillShare`, one rule on every UI).
public struct Prefill: Equatable, Sendable {
    /// A prompt this short is read in a blink: a bar that flashes full says nothing.
    public static let barMinTokens = 256
    /// Past this much reading, the words own up to a long message's wait.
    public static let longReadSeconds: Double = 10

    public var total: Int
    public var cached: Int
    public var processed: Int

    public init(total: Int, cached: Int, processed: Int) {
        self.total = total
        self.cached = cached
        self.processed = processed
    }

    public init?(_ data: JSON) {
        guard let t = data["total"].int64, let c = data["cached"].int64, let p = data["processed"].int64 else { return nil }
        self.init(total: Int(t), cached: Int(c), processed: Int(p))
    }

    /// The share read so far, 0...1; a prompt the context already held is read whole.
    public var share: Double {
        let todo = total - cached
        guard todo > 0 else { return 1 }
        return min(1, max(0, Double(processed) / Double(todo)))
    }

    public var reading: Bool { share < 1 }
    public var worthABar: Bool { total - cached >= Self.barMinTokens }
}
