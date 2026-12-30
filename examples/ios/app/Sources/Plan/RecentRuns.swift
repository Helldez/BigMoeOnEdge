import BmoeKit
import SwiftUI

/// The runs this server made, newest first: the model, whether the plan set it up or the person
/// changed something, the speed it was expected at against the speed it wrote at, and Load again,
/// which opens the run as it was (its settings and its plan) without measuring anything. Asked again
/// after every finished answer and every change of the engine's state. `onFailure`: says why a load
/// could not start.
struct RecentRuns: View {
    @EnvironmentObject private var engine: Engine
    var title: String = Words.t("machine.tab.runs")
    var onFailure: (String) -> Void = { _ in }
    @State private var runs: [RunEntry]?
    @State private var asked = ""

    private var busy: Bool { !asked.isEmpty || engine.info?.busyLoading == true }
    /// What brings the list back: a finished answer, and a load begun or ended.
    private var refreshKey: String { "\(engine.turnsDone)/\(engine.info?.state.rawValue ?? "")/\(engine.info?.model?.path ?? "")" }

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            SectionTitle(title)
            if let runs {
                if runs.isEmpty {
                    Text(Words.t("machine.runs.none")).font(.ui(13)).foregroundStyle(Palette.muted)
                } else {
                    ForEach(runs) { row($0) }
                    Text(Words.t("machine.runs.note")).font(.ui(12)).foregroundStyle(Palette.muted)
                }
            } else {
                Skeleton()
            }
        }
        .task(id: refreshKey) { await refresh() }
    }

    private func refresh() async { runs = (try? await engine.api.runs()) ?? runs ?? [] }

    private func loadAgain(_ r: RunEntry) {
        guard !busy, !r.runID.isEmpty else { return }
        asked = r.runID
        Task {
            do {
                try await engine.loadRun(r.runID)
            } catch {
                onFailure(error.localizedDescription)
            }
            asked = ""
            await refresh()
        }
    }

    @ViewBuilder
    private func loadButton(_ r: RunEntry) -> some View {
        if r.current {
            Badge(text: Words.t("machine.runs.current"), color: Palette.ok)
        } else if !r.runID.isEmpty, r.loadable {
            Button(asked == r.runID ? Words.t("machine.runs.loading") : Words.t("machine.runs.loadAgain")) { loadAgain(r) }
                .buttonStyle(.appSecondary).disabled(busy)
        } else if !r.runID.isEmpty {
            Text(Words.t("machine.runs.gone")).font(.ui(12)).foregroundStyle(Palette.muted)
        }
    }

    private func row(_ r: RunEntry) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack(alignment: .firstTextBaseline) {
                Text(r.model).font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text).lineLimit(1).truncationMode(.middle)
                Spacer()
                Badge(text: r.auto ? Words.t("machine.runs.auto") : Words.t("machine.runs.manual"), color: r.auto ? Palette.ok : Palette.muted)
            }
            Text(r.started.formatted(date: .abbreviated, time: .shortened)).font(.ui(12)).foregroundStyle(Palette.muted)
            ForEach(r.changed, id: \.key) { c in
                Text("\(c.label): \(c.valueText)").font(.figure(12)).foregroundStyle(Palette.muted)
            }
            HStack(spacing: Grid.m) {
                Text("\(Words.t("machine.runs.expected")) \(r.predictedTokS.map { Advisor.rate($0) } ?? "-")")
                Text("\(Words.t("machine.runs.measured")) \(r.measuredTokS > 0 ? Advisor.rate(r.measuredTokS) : "-")")
                if let p = r.pace {
                    Badge(text: "\(p >= 1 ? "+" : "")\(Int(((p - 1) * 100).rounded()))%", color: p >= 1 ? Palette.ok : Palette.warn)
                }
            }
            .font(.figure(13)).foregroundStyle(Palette.text)
            loadButton(r)
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .box()
    }
}
