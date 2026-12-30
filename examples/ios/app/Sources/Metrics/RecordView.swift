import BmoeKit
import Charts
import SwiftUI

/// One record: one chart per column with its meaning, two columns side by side, each answer in
/// numbers and what the run was opened with. Share hands the CSV on; Delete asks the server.
struct RecordView: View {
    @EnvironmentObject private var engine: Engine
    @Environment(\.dismiss) private var dismiss
    let record: MetricsRecord
    var deleted: () -> Void = {}
    @State private var loaded: LoadedRecord?
    @State private var error: String?
    @State private var column = "wall_ms"
    @State private var first = ""
    @State private var second = ""

    var body: some View {
        Page {
            if let f = loaded?.file {
                if !f.label.isEmpty { Text(f.label).font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text) }
                Text(Words.t("metrics.records.rows", ["n": f.rows.count, "columns": f.header.count]))
                    .font(.ui(12)).foregroundStyle(Palette.muted)
                if f.plottable.isEmpty {
                    Text(Words.t("metrics.records.nothing")).foregroundStyle(Palette.muted)
                } else {
                    chart(f)
                    correlate(f)
                }
                answers(f)
                RunConfig(file: f, changed: [])
                NavigationLink(Words.t("metrics.records.columns")) { ColumnsGlossary(columns: f.header) }
            } else if let error {
                Text("\(Words.t("metrics.records.openFailed")) \(error)").foregroundStyle(Palette.warn)
            } else {
                ProgressView().frame(maxWidth: .infinity)
            }
        }
        .navigationTitle(record.name)
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ToolbarItemGroup(placement: .navigationBarTrailing) {
                if let url = loaded?.shared {
                    ShareLink(item: url).tint(Palette.onShell).accessibilityLabel(Words.t("metrics.records.share"))
                }
                // The record being written stays until another model is loaded.
                if !record.current {
                    Button(role: .destructive) { Task { await delete() } } label: { Image(systemName: "trash") }
                        .tint(Palette.onShell)
                        .accessibilityLabel(Words.t("action.delete"))
                }
            }
        }
        .task { await load() }
    }

    private func load() async {
        do {
            let r = try await LoadedRecord.load(record.name, engine: engine)
            loaded = r
            let cols = r.file.plottable
            if !cols.contains(column) { column = cols.first ?? "" }
            first = cols.first { $0 == "wall_ms" } ?? cols.first ?? ""
            second = cols.first { $0 != first && ($0 == "flash_wait_ms" || $0 == "majflt") } ?? cols.first { $0 != first } ?? first
        } catch {
            self.error = error.localizedDescription
        }
    }

    private func delete() async {
        do {
            try await engine.api.deleteMetricsRecord(record.name)
            deleted()
            dismiss()
        } catch {
            self.error = error.localizedDescription
        }
    }

    private func chart(_ f: MetricsFile) -> some View {
        let values = f.column(column) ?? []
        return VStack(alignment: .leading, spacing: Grid.s) {
            ColumnPicker(title: Words.t("metrics.records.compare.column"), columns: f.plottable, selection: $column)
            if let help = MetricColumn.help(column) { Text(help).font(.ui(12)).foregroundStyle(Palette.muted) }
            Chart(SeriesPoint.of(values, series: column)) { p in
                LineMark(x: .value("x", p.x), y: .value("y", p.y))
                    .foregroundStyle(Palette.accentInk)
                    .interpolationMethod(.stepCenter)
            }
            .frame(height: 200)
            if let s = ColumnStats(values) {
                Text(Words.t("metrics.records.range", ["min": Self.num(s.min), "mean": Self.num(s.mean), "max": Self.num(s.max)]))
                    .font(.figure(12)).foregroundStyle(Palette.muted)
            }
        }
        .card()
    }

    /// Two columns of this record on one chart, each stretched to its own height, and how closely
    /// they move together.
    private func correlate(_ f: MetricsFile) -> some View {
        let a = f.column(first) ?? [], b = f.column(second) ?? []
        let la = MetricColumn.label(first), lb = MetricColumn.label(second)
        let points = SeriesPoint.of(MetricsMath.normalized(a), series: la) + SeriesPoint.of(MetricsMath.normalized(b), series: lb)
        let r = MetricsMath.pearson(a, b)
        return VStack(alignment: .leading, spacing: Grid.s) {
            SectionTitle(Words.t("metrics.records.correlate"))
            ColumnPicker(title: Words.t("metrics.records.correlate.first"), columns: f.plottable, selection: $first)
            ColumnPicker(title: Words.t("metrics.records.correlate.second"), columns: f.plottable, selection: $second)
            Chart(points) { p in
                LineMark(x: .value("x", p.x), y: .value("y", p.y), series: .value("series", p.series))
                    .foregroundStyle(by: .value("series", p.series))
            }
            .chartYAxis(.hidden)
            .chartForegroundStyleScale([la: Palette.accentInk, lb: Palette.warn])
            .frame(height: 200)
            Text(r.map { Words.t("metrics.records.r.value", ["r": TurnFigures.fixed($0, 2), "words": Words.t(MetricsMath.strengthKey($0))]) }
                 ?? Words.t("metrics.records.r.unknown"))
                .font(.ui(14, weight: .medium)).foregroundStyle(Palette.text)
            Text(Words.t("metrics.records.correlate.axes")).font(.ui(12)).foregroundStyle(Palette.muted)
        }
        .card()
    }

    private func answers(_ f: MetricsFile) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            SectionTitle(Words.tp("metrics.records.answers", f.summaries.count))
            ForEach(Array(f.summaries.enumerated()), id: \.offset) { _, s in
                let rate = s["tok/s"].flatMap(Double.init).map { Words.t("figure.rate", ["rate": TurnFigures.fixed($0, 1)]) }
                Text([rate, s["tokens"].map { "\(Words.t("done.tokens")) \($0)" },
                      s["cache_hit_pct"].flatMap(Double.init).flatMap { $0 >= 0 ? Words.t("figure.cache.value", ["n": Int($0.rounded())]) : nil },
                      s["cancelled"] != nil ? Words.t("done.stopped") : nil]
                    .compactMap { $0 }.joined(separator: ", "))
                    .font(.ui(13)).foregroundStyle(Palette.text)
            }
        }
        .card()
    }

    /// Enough digits to tell two runs apart, without a column of noise.
    static func num(_ v: Double) -> String {
        abs(v) >= 1000 ? TurnFigures.fixed(v, 0) : abs(v) >= 10 ? TurnFigures.fixed(v, 1) : TurnFigures.fixed(v, 2)
    }
}

/// A menu of a record's columns, each by its plain name.
struct ColumnPicker: View {
    let title: String
    let columns: [String]
    @Binding var selection: String

    var body: some View {
        Picker(title, selection: $selection) {
            ForEach(columns, id: \.self) { Text(MetricColumn.label($0)).tag($0) }
        }
        .pickerStyle(.menu)
        .tint(Palette.accent)
    }
}

/// What a run was opened with: the preamble, each setting by the parameter table's label (never a
/// copy kept here); a key the table does not know shows under its own name. `changed` marks the
/// keys two compared records differ in.
struct RunConfig: View {
    @EnvironmentObject private var engine: Engine
    let file: MetricsFile
    let changed: Set<String>
    var tint: Color = Palette.accentInk

    var body: some View {
        let byKey = Dictionary(engine.params.map { (MetricsFile.preambleKey($0.key), $0) }, uniquingKeysWith: { a, _ in a })
        Fold(title: Words.tp("metrics.records.config.show", file.info.count), open: !changed.isEmpty) {
            if file.info.isEmpty {
                Text(Words.t("metrics.records.config.unknown")).font(.ui(13)).foregroundStyle(Palette.muted)
            }
            ForEach(file.info.keys.sorted(), id: \.self) { k in
                HStack(alignment: .firstTextBaseline) {
                    Text(byKey[k]?.label ?? k).font(.ui(12)).foregroundStyle(byKey[k]?.lossy == true ? Palette.warn : Palette.muted)
                    Spacer()
                    Text(file.info[k] ?? "").font(.code).foregroundStyle(changed.contains(k) ? tint : Palette.text)
                        .fontWeight(changed.contains(k) ? .bold : .regular)
                }
            }
        }
    }
}

/// What each column means, in the dictionary's words.
struct ColumnsGlossary: View {
    let columns: [String]

    var body: some View {
        Page {
            ForEach(columns, id: \.self) { c in
                VStack(alignment: .leading, spacing: 2) {
                    Text(MetricColumn.label(c)).font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text)
                    Text(c).font(.code).foregroundStyle(Palette.muted)
                    if let help = MetricColumn.help(c) { Text(help).font(.ui(13)).foregroundStyle(Palette.muted) }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }
        }
        .navigationTitle(Words.t("metrics.records.columns"))
        .navigationBarTitleDisplayMode(.inline)
    }
}

/// Two records, one column, one scale: the magnitudes are the comparison.
struct CompareView: View {
    @EnvironmentObject private var engine: Engine
    let a: String
    let b: String
    @State private var fa: MetricsFile?
    @State private var fb: MetricsFile?
    @State private var column = ""
    @State private var error: String?

    var body: some View {
        Page {
            if let fa, let fb {
                let shared = MetricsMath.shared(fa, fb)
                if shared.isEmpty {
                    Text(Words.t("metrics.records.compare.none")).foregroundStyle(Palette.muted)
                } else {
                    VStack(alignment: .leading, spacing: Grid.s) {
                        ColumnPicker(title: Words.t("metrics.records.compare.column"), columns: shared, selection: $column)
                        if let help = MetricColumn.help(column) { Text(help).font(.ui(12)).foregroundStyle(Palette.muted) }
                        Chart(SeriesPoint.of(fa.column(column) ?? [], series: a) + SeriesPoint.of(fb.column(column) ?? [], series: b)) { p in
                            LineMark(x: .value("x", p.x), y: .value("y", p.y), series: .value("series", p.series))
                                .foregroundStyle(by: .value("series", p.series))
                        }
                        .chartForegroundStyleScale([a: Palette.accentInk, b: Palette.warn])
                        .chartLegend(.hidden)
                        .frame(height: 220)
                        legend(a, fa, Palette.accentInk)
                        legend(b, fb, Palette.warn)
                        Text(Words.t("metrics.records.compare.axes")).font(.ui(12)).foregroundStyle(Palette.muted)
                    }
                    .card()
                }
                let changed = MetricsMath.differing(fa, fb)
                RunConfig(file: fa, changed: changed, tint: Palette.accentInk)
                RunConfig(file: fb, changed: changed, tint: Palette.warn)
            } else if let error {
                Text("\(Words.t("metrics.records.openFailed")) \(error)").foregroundStyle(Palette.warn)
            } else {
                ProgressView().frame(maxWidth: .infinity)
            }
        }
        .navigationTitle(Words.t("metrics.records.compare"))
        .navigationBarTitleDisplayMode(.inline)
        .task { await load() }
    }

    private func legend(_ name: String, _ f: MetricsFile, _ colour: Color) -> some View {
        HStack(alignment: .top, spacing: Grid.s) {
            RoundedRectangle(cornerRadius: 3).fill(colour).frame(width: 12, height: 12).padding(.top, 3)
            VStack(alignment: .leading, spacing: 2) {
                Text(name).font(.ui(13, weight: .semibold)).foregroundStyle(Palette.text).lineLimit(1).truncationMode(.middle)
                if !f.label.isEmpty { Text(f.label).font(.ui(12)).foregroundStyle(Palette.muted) }
                if let s = ColumnStats(f.column(column) ?? []) {
                    Text(Words.t("metrics.records.range", ["min": RecordView.num(s.min), "mean": RecordView.num(s.mean),
                                                           "max": RecordView.num(s.max)]))
                        .font(.figure(12)).foregroundStyle(Palette.muted)
                }
            }
        }
    }

    private func load() async {
        do {
            let ra = try await LoadedRecord.load(a, engine: engine)
            let rb = try await LoadedRecord.load(b, engine: engine)
            fa = ra.file
            fb = rb.file
            let shared = MetricsMath.shared(ra.file, rb.file)
            // The hit rate is where a change of settings shows first.
            column = shared.first { $0 == "cache_hit_pct" } ?? shared.first ?? ""
        } catch {
            self.error = error.localizedDescription
        }
    }
}
