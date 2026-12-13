import BmoeKit
import SwiftUI

/// The engine's log (`GET /api/log`): the last lines it wrote, read again as it writes more, and
/// Share, which hands the same lines as a file (`GET /api/log/text`) to another app, for a report.
struct EngineLogSection: View {
    @EnvironmentObject private var engine: Engine
    @State private var lines: [String] = []
    @State private var file: URL?
    @State private var error: String?

    /// What the card shows; Share carries every line the server keeps.
    static let shown = 40

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            HStack {
                SectionTitle(Words.t("log.title"))
                Spacer()
                Button { Task { await read() } } label: { Image(systemName: "arrow.clockwise") }
                    .accessibilityLabel(Words.t("log.refresh"))
                if let file {
                    ShareLink(item: file) { Image(systemName: "square.and.arrow.up") }
                        .accessibilityLabel(Words.t("metrics.records.share"))
                }
            }
            Text(Words.t("log.help")).font(.ui(12)).foregroundStyle(Palette.muted)
            if let error {
                Text("\(Words.t("log.failed")) \(error)").font(.ui(13)).foregroundStyle(Palette.warn)
            } else if lines.isEmpty {
                Text(Words.t("log.empty")).font(.ui(13)).foregroundStyle(Palette.muted)
            } else {
                Text(lines.suffix(Self.shown).joined(separator: "\n"))
                    .font(.code).foregroundStyle(Palette.muted).textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .card(padding: 12)
            }
        }
        // Read again a moment after the engine logs, so a burst of lines is one read.
        .task(id: engine.logEvents) {
            if engine.logEvents > 0 { try? await Task.sleep(nanoseconds: 1_000_000_000) }
            guard !Task.isCancelled else { return }
            await read()
        }
    }

    private func read() async {
        do {
            let api = try engine.api
            lines = try await api.logLines()
            file = SharedFile.write(try await api.logText(), named: "bmoe-engine.log")
            error = nil
        } catch {
            self.error = error.localizedDescription
        }
    }
}

/// A file handed to another app: what the server sent, written where Share can read it.
enum SharedFile {
    static func write(_ data: Data, named name: String) -> URL? {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("shared", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        // The server's names are plain; a slash would still reach outside the folder.
        let url = dir.appendingPathComponent(name.replacingOccurrences(of: "/", with: "_"))
        return (try? data.write(to: url, options: .atomic)) == nil ? nil : url
    }
}
