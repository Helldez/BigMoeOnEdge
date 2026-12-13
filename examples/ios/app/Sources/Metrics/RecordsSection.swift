import BmoeKit
import SwiftUI

/// The records the server keeps (`GET /api/metrics/records`): one per loaded model while Record
/// each run is on, newest first. A tap opens one; ticking two compares them.
struct RecordsSection: View {
    @EnvironmentObject private var engine: Engine
    @State private var records = MetricsRecords.empty
    @State private var ticked: [String] = []
    @State private var error: String?

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            SectionTitle(Words.t("metrics.records.title"), trailing: records.records.isEmpty ? nil : "\(records.records.count)")
            Toggle(isOn: Binding(get: { records.recording }, set: { on in Task { await setRecording(on) } })) {
                VStack(alignment: .leading, spacing: 2) {
                    Text(Words.t("metrics.records.recording")).foregroundStyle(Palette.text)
                    Text(Words.t("metrics.records.recording.help")).font(.ui(12)).foregroundStyle(Palette.muted)
                }
            }
            .tint(Palette.accent)
            if let error { Text("\(Words.t("metrics.records.failed")) \(error)").font(.ui(13)).foregroundStyle(Palette.warn) }
            if records.records.isEmpty {
                Text(records.recording ? Words.t("metrics.records.none.on") : Words.t("metrics.records.none"))
                    .font(.ui(15)).foregroundStyle(Palette.muted)
            } else if records.records.count > 1 {
                Text(Words.t("metrics.records.tickTwo")).font(.ui(12)).foregroundStyle(Palette.muted)
            }
            ForEach(records.records) { r in row(r) }
            if ticked.count == 2 {
                NavigationLink {
                    CompareView(a: ticked[0], b: ticked[1])
                } label: {
                    Text(Words.t("metrics.records.compare")).frame(maxWidth: .infinity)
                }
                .buttonStyle(.appPrimary)
            }
        }
        .task { await refresh() }
        .refreshable { await refresh() }
        // A model loaded or an answer done: the list and the current record's size moved.
        .onChange(of: engine.lastDone) { _ in Task { await refresh() } }
        .onChange(of: engine.info?.model?.path) { _ in Task { await refresh() } }
    }

    private func row(_ r: MetricsRecord) -> some View {
        HStack(spacing: Grid.s) {
            Button { tick(r.name) } label: {
                Image(systemName: ticked.contains(r.name) ? "checkmark.square.fill" : "square").font(.ui(20))
                    .foregroundStyle(ticked.contains(r.name) ? Palette.accentInk : Palette.muted)
                    .frame(minWidth: 44, minHeight: 44)
            }
            .buttonStyle(.plain)
            .accessibilityLabel(Words.t("metrics.records.tick", ["name": r.name]))
            .accessibilityAddTraits(ticked.contains(r.name) ? .isSelected : [])
            NavigationLink {
                RecordView(record: r, deleted: { Task { await refresh() } })
            } label: {
                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(r.name).foregroundStyle(Palette.text).lineLimit(1).truncationMode(.middle)
                        Text("\(r.modified.formatted(date: .abbreviated, time: .shortened)), \(ByteText.format(r.bytes))")
                            .font(.ui(12)).foregroundStyle(Palette.muted)
                    }
                    Spacer()
                    if r.current { Badge(text: Words.t("metrics.records.current"), color: Palette.accent) }
                    Image(systemName: "chevron.right").foregroundStyle(Palette.muted)
                }
            }
            .buttonStyle(.plain)
        }
        .padding(.vertical, 4).padding(.trailing, 12)
        .box()
    }

    /// Two at most: the oldest tick lets go for the new one.
    private func tick(_ name: String) {
        if let i = ticked.firstIndex(of: name) {
            ticked.remove(at: i)
        } else {
            ticked.append(name)
            if ticked.count > 2 { ticked.removeFirst() }
        }
    }

    private func refresh() async {
        do {
            records = try await engine.api.metricsRecords()
            ticked.removeAll { name in !records.records.contains { $0.name == name } }
            error = nil
        } catch {
            self.error = error.localizedDescription
        }
    }

    private func setRecording(_ on: Bool) async {
        do {
            records.recording = try await engine.api.setMetricsRecording(on)
            error = nil
            await refresh()
        } catch {
            self.error = error.localizedDescription
        }
    }
}

/// A record read from the server: what it says, and the file Share hands on.
struct LoadedRecord {
    let file: MetricsFile
    let shared: URL?

    @MainActor
    static func load(_ name: String, engine: Engine) async throws -> LoadedRecord {
        let data = try await engine.api.metricsRecord(name)
        return LoadedRecord(file: MetricsFile(text: String(decoding: data, as: UTF8.self)), shared: SharedFile.write(data, named: name))
    }
}

/// One point of a line: the token's place in the record and its value.
struct SeriesPoint: Identifiable {
    let series: String
    let x: Int
    let y: Double
    var id: String { "\(series)/\(x)" }

    static func of(_ values: [Double?], series: String) -> [SeriesPoint] {
        values.enumerated().compactMap { i, v in v.map { SeriesPoint(series: series, x: i + 1, y: $0) } }
    }
}

extension MetricsFile {
    /// What the run was, in a few words: the model and whether it streamed.
    var label: String {
        var parts: [String] = []
        if let m = info["model"] { parts.append(m) }
        if let s = info["streaming"] { parts.append(s == "1" ? Words.t("metrics.records.streamed") : Words.t("metrics.records.notStreamed")) }
        return parts.joined(separator: ", ")
    }
}
