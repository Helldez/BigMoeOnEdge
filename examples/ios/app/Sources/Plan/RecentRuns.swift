import BmoeKit
import SwiftUI

/// The runs this server made, newest first: the model, whether the plan set it up or the person
/// changed something, and the speed it was expected at against the speed it wrote at.
struct RecentRuns: View {
    @EnvironmentObject private var engine: Engine
    @State private var runs: [RunEntry]?

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            SectionTitle(Words.t("machine.tab.runs"))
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
        .task(id: engine.turnsDone) { runs = (try? await engine.api.runs()) ?? runs ?? [] }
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
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .box()
    }
}
