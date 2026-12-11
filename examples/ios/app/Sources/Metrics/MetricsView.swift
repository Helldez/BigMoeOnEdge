import BmoeKit
import SwiftUI

/// Metrics (docs/screens.md): what the engine measured about its own work, live, the records the
/// server keeps of it, and the engine's log.
struct MetricsView: View {
    var body: some View {
        Page {
            Text(Words.t("metrics.lead")).font(.ui(13)).foregroundStyle(Palette.muted)
            LiveCard()
            RecordsSection()
            EngineLogSection()
        }
    }
}

/// The live card and the last answer's account, in the words the web UI's Metrics page and the
/// figures under an answer use: the rate now, waiting for the disk and what was found in memory
/// now; then where each token's time went in the last answer, as whole shares that add up to 100
/// (the same split as under the answer), and that answer's figures. No raw milliseconds per term:
/// the split says them.
struct LiveCard: View {
    @EnvironmentObject private var engine: Engine

    var body: some View {
        let t = engine.live
        let b = t.breakdown
        let done = engine.lastDone.map(TurnSummary.init)
        VStack(alignment: .leading, spacing: Grid.l) {
            VStack(alignment: .leading, spacing: Grid.m) {
                SectionTitle(Words.t("metrics.speed"), trailing: t.step == 0 ? nil : TurnFigures.grouped(t.step))
                if engine.info?.model == nil {
                    Text(Words.t("metrics.noModel.help")).font(.ui(15)).foregroundStyle(Palette.muted)
                } else if t.step == 0 {
                    Text(Words.t("metrics.empty.help")).font(.ui(15)).foregroundStyle(Palette.muted)
                } else {
                    HStack(alignment: .firstTextBaseline) {
                        Text(TurnFigures.fixed(t.rate, 1)).font(.figure(40, bold: true)).foregroundStyle(Palette.accentInk)
                        Text(Words.t("unit.tokPerSec")).font(.ui(16)).foregroundStyle(Palette.muted)
                    }
                    if let done {
                        Text(Words.t("metrics.speed.avg", ["rate": TurnFigures.fixed(done.tokS, 1)])).font(.ui(12)).foregroundStyle(Palette.muted)
                    }
                    if engine.info?.model?.streaming == false {
                        Text(Words.t("metrics.noStreaming")).font(.ui(12)).foregroundStyle(Palette.muted)
                    }
                    if !t.finished, t.wallMs > 0 {
                        Text(Words.t("metrics.disk.wait", ["pct": "\(Int((100 * t.flashWaitMs / t.wallMs).rounded()))%"]))
                            .font(.ui(13)).foregroundStyle(Palette.muted)
                    }
                    // The processor's heat, where the system reports it: a hot one slows itself down.
                    if t.cpuTempC > 0 {
                        Text(Words.t("metrics.cpuTemp", ["temp": TurnFigures.fixed(t.cpuTempC, 1)])).font(.figure(13)).foregroundStyle(Palette.muted)
                    }
                    LazyVGrid(columns: [GridItem(.flexible()), GridItem(.flexible())], alignment: .leading, spacing: Grid.m) {
                        if !t.finished {
                            Figure(value: t.cacheHitPct < 0 ? Words.t("metrics.cache.none") : "\(Int(t.cacheHitPct.rounded()))%",
                                   label: Words.t("metrics.cache") + ". "
                                       + (t.cacheBudgetMiB > 0 ? Words.t("metrics.cache.budget", ["size": ByteText.mib(t.cacheBudgetMiB)])
                                           : Words.t("metrics.cache.none")))
                        }
                        Figure(value: b.cpuBusyPct >= 0 ? String(format: "%.0f%%", b.cpuBusyPct) : "–", label: Words.t("meter.compute"))
                        Figure(value: b.faultsPerToken >= 0 ? String(format: "%.1f", b.faultsPerToken) : "–", label: Words.t("done.rereads"))
                    }
                }
            }
            if let done {
                let split = TurnFigures.timeShares(done)
                if !split.isEmpty { TimeSplit(shares: split) }
                lastAnswer(done)
            }
        }
        .card()
    }

    /// The last answer's account, as the web UI's: its rows in the figures' words.
    private func lastAnswer(_ d: TurnSummary) -> some View {
        let t = engine.live
        let nCtx = engine.info?.model?.nCtx ?? 0
        var rows: [(String, String)] = [
            (Words.t("done.tokens"), "\(t.step)" + (d.cancelled ? " (\(Words.t("done.stopped")))" : "")),
            (Words.t("figure.speed"), Words.t("figure.rate", ["rate": TurnFigures.fixed(d.tokS, 1)])),
            (Words.t("figure.prompt"), Words.t("figure.prompt.value", ["rate": TurnFigures.fixed(d.promptTokS, 1), "n": max(0, d.nPrompt),
                                                                      "s": TurnFigures.fixed(d.prefillS, 1)])),
            (Words.t("done.first"), t.ttftSeconds >= 0 ? Words.t("status.elapsed", ["s": TurnFigures.fixed(t.ttftSeconds, 2)]) : "–"),
            (Words.t("figure.context"), nCtx > 0
                ? Words.t("figure.context.value", ["used": TurnFigures.grouped(max(0, d.nPast)), "total": TurnFigures.grouped(nCtx)])
                : TurnFigures.grouped(max(0, d.nPast))),
            (Words.t("figure.cache"), d.cacheHitPct < 0 ? Words.t("metrics.cache.none")
                : Words.t("figure.cache.value", ["n": Int(d.cacheHitPct.rounded())])),
            (Words.t("done.read"), t.readMiB >= 0 ? ByteText.mib(t.readMiB) : "–"),
        ]
        // The cache's own account, which a field report could only read from the command line.
        if t.cacheBudgetMiB > 0 && t.cacheResidentMiB >= 0 {
            rows.append((Words.t("done.cacheSize"), Words.t("done.cacheSize.value", ["held": ByteText.mib(t.cacheResidentMiB),
                                                                                   "budget": ByteText.mib(t.cacheBudgetMiB)])))
        }
        if t.cacheBudgetMiB > 0 && t.cacheRereadsPerToken >= 0 {
            rows.append((Words.t("done.rereads"), Words.t("done.rereads.value", ["n": TurnFigures.fixed(t.cacheRereadsPerToken, 1)])))
        }
        if t.readMiB > 0 && t.avgFlashWaitMs >= 0 {
            rows.append((Words.t("figure.disk"), Words.t("done.wait.value", ["ms": TurnFigures.fixed(t.avgFlashWaitMs, 0)])))
        }
        if d.mtpDrafted > 0 {
            rows.append((Words.t("figure.drafts"), Words.t("figure.drafts.value", ["kept": d.mtpAccepted, "drafted": d.mtpDrafted])))
        }
        return VStack(alignment: .leading, spacing: Grid.s) {
            Text(Words.t("metrics.last")).font(.ui(16, weight: .semibold)).foregroundStyle(Palette.text)
            ForEach(rows, id: \.0) { row in
                // The figures' rule: a long value under its label, left-aligned.
                Group {
                    if TurnFigure.valueOnOwnLine(row.1) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(row.0).font(.ui(14)).foregroundStyle(Palette.muted)
                            Text(row.1).font(.figure(14)).foregroundStyle(Palette.text).fixedSize(horizontal: false, vertical: true)
                        }
                    } else {
                        HStack(alignment: .firstTextBaseline, spacing: Grid.m) {
                            Text(row.0).font(.ui(14)).foregroundStyle(Palette.muted)
                            Spacer(minLength: Grid.s)
                            Text(row.1).font(.figure(14)).foregroundStyle(Palette.text)
                        }
                    }
                }
                .accessibilityElement(children: .combine)
            }
        }
    }
}

/// Where each token's time went in the last answer: one bar of whole shares that add up to 100,
/// and its legend. The colours are the web's: computing in the accent, the disk in the warning's,
/// the cache in ok, other in the strong line.
struct TimeSplit: View {
    let shares: [TimeShare]

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            Text(Words.t("metrics.split")).font(.ui(16, weight: .semibold)).foregroundStyle(Palette.text)
            GeometryReader { g in
                HStack(spacing: 2) {
                    ForEach(shares, id: \.key) { s in
                        Rectangle().fill(Self.colour(s.key))
                            .frame(width: max(0, (g.size.width - 2 * CGFloat(shares.count - 1)) * CGFloat(s.pct) / 100))
                    }
                }
            }
            .frame(height: 12)
            .background(Palette.surface2)
            .clipShape(RoundedRectangle(cornerRadius: 2))
            .accessibilityElement()
            .accessibilityLabel(shares.map { "\(Self.name($0.key)) \($0.pct)%" }.joined(separator: ", "))
            ForEach(shares, id: \.key) { s in
                HStack(spacing: Grid.s) {
                    RoundedRectangle(cornerRadius: 3).fill(Self.colour(s.key)).frame(width: 12, height: 12)
                    Text(Self.name(s.key)).font(.ui(14)).foregroundStyle(Palette.text)
                    Text("\(s.pct)%").font(.figure(14)).foregroundStyle(Palette.muted)
                }
                .accessibilityElement(children: .combine)
            }
        }
    }

    static func name(_ k: TimeShare.Key) -> String {
        switch k {
        case .compute: return Words.t("metrics.split.compute")
        case .disk: return Words.t("metrics.split.disk")
        case .mgmt: return Words.t("metrics.split.mgmt")
        case .other: return Words.t("metrics.split.other")
        }
    }

    static func colour(_ k: TimeShare.Key) -> Color {
        switch k {
        case .compute: return Palette.accent
        case .disk: return Palette.warn
        case .mgmt: return Palette.ok
        case .other: return Palette.lineStrong
        }
    }
}

