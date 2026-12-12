import BmoeKit
import SwiftUI

/// The first run (docs/screens.md, "First run"): the web's three steps and words. 1 This machine, as
/// the planner found it; 2 a model (one that fits in memory beside one larger than it); 3 its
/// download, with the time left, and the model loads by itself when the download ends; the
/// conversation opens once the engine says it is ready. Shown on Models while the phone has no model and none is
/// coming; Skip, More models and Import a file stay one tap away. The app's own download, load and
/// catalog do the work; nothing here decides anything about the engine.
struct SetupView: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var nav: Navigator
    @EnvironmentObject private var chat: ChatModel
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    /// The rows Models built, so the entry's state is read the one way the list reads it.
    let rows: [Library.Row]
    var importFile: () -> Void

    @State private var pick: String?
    @State private var samples: [ETA.Sample] = []
    @State private var started = false
    @State private var actionError: String?
    /// The person asked to pick another model over a paused download, for this visit.
    @State private var repick = false
    /// The person moved on from the machine step, for this visit.
    @State private var machineSeen = false
    /// What each picked model is on this device, by the server's check of its header: asked when a
    /// model becomes the pick, the suggested one included, and kept for the visit.
    @State private var checks: [String: CheckState] = [:]

    private var ramBytes: Int64 { (engine.info?.ramTotalMiB ?? 0) * 1024 * 1024 }
    private var catalog: [CatalogEntry] { engine.models.catalog }
    private var chosen: CatalogEntry? {
        let id = pick ?? nav.setupEntry
        return catalog.first { $0.id == id } ?? Setup.recommended(catalog, ramBytes: ramBytes)
    }
    private var row: Library.Row? { chosen.flatMap { e in rows.first { $0.entry?.id == e.id } } }
    private var step: Int { Setup.step(row?.state, loading: engine.loading, repick: repick) }
    /// The chosen model has part of it here and is not downloading: step 2 with Resume.
    private var paused: Bool { row?.state == .partial }

    var body: some View {
        VStack(spacing: Grid.l) {
            head
            StepsIndicator(current: Setup.shown(modelStep: step, machineSeen: machineSeen || repick))
            if Setup.shown(modelStep: step, machineSeen: machineSeen || repick) == 1 { machine } else { sheet }
            links
        }
        .frame(maxWidth: .infinity)
        .onChange(of: engine.downloads[chosen?.id ?? ""]?.received) { got in sample(got) }
        .onChange(of: step) { _ in startIfReady() }
        .onChange(of: row?.state) { _ in startIfReady() }
        .onAppear { startIfReady() }
        // The conversation opens when the model can answer, not when the load request returns.
        .onChange(of: engine.ready) { ready in
            guard ready, started else { return }
            nav.setupEntry = nil
            chat.newChat()
            nav.open(.chat)
        }
    }

    // MARK: the head

    private var head: some View {
        VStack(spacing: Grid.s) {
            SealedLogo(mood: StatusWords.say(.of(engine: engine)).mood).padding(.bottom, Grid.s)
            Text(Words.t("setup.title")).font(.display(24)).foregroundStyle(Palette.text)
                .accessibilityAddTraits(.isHeader)
        }
        .multilineTextAlignment(.center)
        .padding(.top, Grid.m)
    }

    // MARK: this machine

    /// Step one: this phone as the planner found it, what a model may hold of its memory (the
    /// planner's figure, or a plain "not measured yet") and its parts; no figure made up here.
    private var machine: some View {
        let plan = engine.plan.flatMap { $0.available ? $0 : nil }
        let host = plan?.host
        return VStack(alignment: .leading, spacing: Grid.m) {
            Text((host?.holdable ?? 0) > 0 ? Words.t("setup.machine.title", ["size": ByteText.format(host!.holdable)])
                 : Words.t("setup.machine.unknown"))
                .font(.display(20)).foregroundStyle(Palette.text).fixedSize(horizontal: false, vertical: true)
                .accessibilityAddTraits(.isHeader)
            if let text = host?.text, !text.isEmpty { Text(text).font(.ui(15)).foregroundStyle(Palette.text) }
            Text(Words.t("setup.machine.streams")).font(.ui(14)).foregroundStyle(Palette.muted)
            Text(Words.t("setup.lead")).font(.ui(14)).foregroundStyle(Palette.muted)
            if let plan { parts(plan) }
            VStack(alignment: .leading, spacing: Grid.s) {
                Button(Words.t("setup.machine.choose")) { machineSeen = true }.buttonStyle(.appPrimary)
                Button(Words.t("setup.machine.have"), action: importFile).buttonStyle(.appSecondary)
            }
        }
        .fixedSize(horizontal: false, vertical: true)
        .frame(maxWidth: .infinity, alignment: .leading)
        .card()
    }

    /// The devices first (the cards before the processor), then the memory and the storage.
    private func parts(_ p: PlanResult) -> some View {
        var rows: [(String, String)] = p.devices.sorted { !$0.cpu && $1.cpu }.map { d in
            let name = d.description.isEmpty ? d.name : d.description
            let threads = engine.info?.cpuThreads ?? 0
            return (name, d.cpu ? (threads > 0 ? Words.t("setup.part.threads", ["n": threads]) : "") : d.backend)
        }
        if let h = p.host {
            rows.append((Words.t("setup.part.memory"),
                         Words.t("setup.part.memory.sub", ["total": ByteText.format(h.memoryTotal), "free": ByteText.format(h.holdable)])))
            if h.storageMibs > 0 {
                let rate = TurnFigures.fixed(h.storageMibs * 1024 * 1024 / 1e9, 1) + " " + Words.t("unit.gbPerSec")
                rows.append((Words.t("machine.storage"), Words.t("machine.storage.rate", ["rate": rate])))
            }
        }
        return VStack(alignment: .leading, spacing: Grid.s) {
            ForEach(rows, id: \.0) { r in
                VStack(alignment: .leading, spacing: 2) {
                    Text(r.0).font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text)
                    if !r.1.isEmpty { Text(r.1).font(.figure(13)).foregroundStyle(Palette.muted) }
                }
                .accessibilityElement(children: .combine)
            }
        }
    }

    // MARK: the sheet

    private var sheet: some View {
        VStack(alignment: .leading, spacing: Grid.m) {
            if !engine.modelsListed {
                Text(engine.serverUp ? Words.t("status.connecting") : Words.t("buddy.unreachable")).font(.ui(15)).foregroundStyle(Palette.muted)
            } else if let e = chosen {
                switch step {
                case 1: pickStep(e)
                case 2: if paused { pausedStep(e) } else { downloadStep(e) }
                default: startStep(e)
                }
                if let actionError, step != 3 { Banner(text: actionError, color: Palette.err) }
            } else {
                Text("\(Words.t("setup.noCatalog")) \(Words.t("nav.models")).").font(.ui(15)).foregroundStyle(Palette.text)
                Button(Words.t("nav.models")) { nav.setupDismissed = true }.buttonStyle(.appSecondary)
            }
        }
        .card()
        .accessibilityElement(children: .contain)
    }

    @ViewBuilder
    private func pickStep(_ chosen: CatalogEntry) -> some View {
        Text(Words.t("setup.pick.title")).font(.display(18)).foregroundStyle(Palette.text).accessibilityAddTraits(.isHeader)
        // Said before the list, with the two ways around it as buttons: the list is a suggestion,
        // and a gguf the person already has must not hide under the sheet.
        Text(Words.t("setup.pick.any"))
            .font(.ui(14)).foregroundStyle(Palette.text).fixedSize(horizontal: false, vertical: true)
        VStack(alignment: .leading, spacing: Grid.s) {
            Button(Words.t("setup.other.have"), action: importFile)
            Button(Words.t("setup.other.find")) { nav.setupDismissed = true }
        }
        .buttonStyle(.appSecondary)
        Text(Words.t("setup.pick.suggested")).font(.ui(15, bold: true)).foregroundStyle(Palette.text).accessibilityAddTraits(.isHeader)
        let choices = Setup.choices(catalog)
        if !choices.isEmpty {
            // One under the other: a catalog's worth of them does not fit side by side.
            VStack(spacing: Grid.s) { ForEach(choices) { choice($0, selected: $0.id == chosen.id) } }
        } else {
            VStack(alignment: .leading, spacing: 4) {
                Text(chosen.title).font(.ui(16, bold: true)).foregroundStyle(Palette.text)
                Text(ByteText.format(chosen.bytes)).font(.ui(13)).foregroundStyle(Palette.muted)
            }
        }
        checkPanel(chosen)
            .task(id: "\(chosen.id) \(engine.serverUp)") { await runCheck(chosen.id) }
        VStack(alignment: .leading, spacing: Grid.s) {
            Button {
                download(chosen)
            } label: {
                Label(engine.partials[chosen.id].map { ByteText.resume(received: $0, total: chosen.bytes) }
                    ?? Words.t("setup.download.size", ["size": ByteText.format(chosen.bytes)]), systemImage: "arrow.down")
            }
            .buttonStyle(.appPrimary)
            .disabled(!engine.serverUp || !checks[chosen.id].mayDownload)
            Text(Words.t("setup.download.help")).font(.ui(13)).foregroundStyle(Palette.muted)
        }
        if case let .failed(why) = engine.downloads[chosen.id]?.state {
            Banner(text: "\(Words.t("setup.downloadFailed")) \(why)", color: Palette.err) {
                Button(Words.t("action.dismiss")) { engine.dismissDownload(chosen.id) }.buttonStyle(.appSecondary)
            }
        }
    }

    private func choice(_ e: CatalogEntry, selected: Bool) -> some View {
        Button { pick = e.id } label: {
            VStack(alignment: .leading, spacing: 4) {
                Text(e.title).font(.ui(16, bold: true)).foregroundStyle(Palette.text).fixedSize(horizontal: false, vertical: true)
                Text(ByteText.format(e.bytes)).font(.ui(13)).foregroundStyle(Palette.muted)
                if case let .done(c) = checks[e.id] {
                    Text(Advisor.Fit(c).word).font(.ui(13, weight: .semibold)).foregroundStyle(checks[e.id]?.tone.color ?? Palette.muted)
                }
            }
            .multilineTextAlignment(.leading)
            .padding(12)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            .background(RoundedRectangle(cornerRadius: Grid.radius, style: .continuous).fill(selected ? Palette.accentTint : Palette.surface))
            .overlay(RoundedRectangle(cornerRadius: Grid.radius, style: .continuous)
                .strokeBorder(selected ? Palette.accent : Palette.line, lineWidth: selected ? 2 : Grid.line))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(selected ? [.isSelected] : [])
    }

    /// Asks the server once for an entry, when the engine can answer.
    private func runCheck(_ id: String) async {
        guard engine.serverUp, checks[id] == nil else { return }
        checks[id] = .pending
        do {
            checks[id] = .done(try await engine.inspectEntry(id))
        } catch {
            checks[id] = .failed(error.localizedDescription)
        }
    }

    /// The server's answer for the pick, in its words and its tone; how it was checked opens on a tap.
    @ViewBuilder
    private func checkPanel(_ e: CatalogEntry) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            switch checks[e.id] {
            case .none, .pending:
                HStack(spacing: Grid.s) {
                    ProgressView()
                    Text(Words.t("setup.check.pending", ["name": e.title])).font(.ui(14)).foregroundStyle(Palette.muted)
                }
            case let .failed(why):
                Text(Words.t("setup.check.failed", ["name": e.title]))
                    .font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text).fixedSize(horizontal: false, vertical: true)
                if !why.isEmpty { Text(why).font(.ui(13)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true) }
            case let .done(c):
                Text("\(e.title): \(c.sentence)").font(.ui(15, weight: .semibold))
                    .foregroundStyle(checks[e.id]?.tone.color ?? Palette.text).fixedSize(horizontal: false, vertical: true)
                if !c.disk.isEmpty {
                    Text(c.disk).font(.ui(13)).foregroundStyle(c.downloadable ? Palette.muted : Palette.err)
                        .fixedSize(horizontal: false, vertical: true)
                }
                DisclosureGroup(Words.t("setup.check.how")) {
                    VStack(alignment: .leading, spacing: 4) {
                        if !c.headline.isEmpty { Text(c.headline).font(.ui(13)).foregroundStyle(Palette.text) }
                        if !c.memory.isEmpty { Text(c.memory).font(.ui(13)).foregroundStyle(Palette.muted) }
                    }
                    .fixedSize(horizontal: false, vertical: true)
                    .frame(maxWidth: .infinity, alignment: .leading)
                }
                .font(.ui(13))
            }
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .overlay(RoundedRectangle(cornerRadius: Grid.radius, style: .continuous).strokeBorder(Palette.line, lineWidth: Grid.line))
    }

    @ViewBuilder
    private func downloadStep(_ e: CatalogEntry) -> some View {
        let p = engine.downloads[e.id]
        let total = (p?.total ?? 0) > 0 ? p!.total : e.bytes
        let got = p?.received ?? 0
        Text(Words.t("setup.downloading", ["name": e.title])).font(.display(18)).foregroundStyle(Palette.text).accessibilityAddTraits(.isHeader)
        Meter(fraction: total > 0 ? Double(got) / Double(total) : 0, height: 10)
        if p?.checking == true {
            Text("Checking the file against the catalog's SHA-256…").font(.ui(14)).foregroundStyle(Palette.muted)
        } else {
            Text(Words.t("progress.ofTotal", ["got": ByteText.format(got), "total": ByteText.format(total),
                                               "pct": total > 0 ? Int((100 * Double(got) / Double(total)).rounded()) : 0]))
                .font(.figure(14)).foregroundStyle(Palette.text)
            if let left = ETA.secondsLeft(samples, total: total) {
                (Text(Words.t("setup.left", ["time": ETA.human(left)])).font(.ui(15, bold: true)).foregroundColor(Palette.text)
                    + Text(ETA.rate(samples).map { ", " + Words.t("setup.speed", ["rate": ByteText.format(Int64($0))]) } ?? "").font(.ui(15)).foregroundColor(Palette.muted))
            } else {
                Text(Words.t("setup.measuring")).font(.ui(15)).foregroundStyle(Palette.muted)
            }
        }
        Text(Words.t("setup.download.keep"))
            .font(.ui(13)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
        Button(Words.t("action.pause")) { engine.cancelDownload(e.id) }.buttonStyle(.appSecondary)
    }

    @ViewBuilder
    private func pausedStep(_ e: CatalogEntry) -> some View {
        let got = row?.partialBytes ?? engine.partials[e.id] ?? 0
        Text(Words.t("setup.paused", ["name": e.title])).font(.display(18)).foregroundStyle(Palette.text).accessibilityAddTraits(.isHeader)
        Meter(fraction: e.bytes > 0 ? min(1, Double(got) / Double(e.bytes)) : 0, height: 10)
        Text(Words.t("setup.paused.help"))
            .font(.ui(13)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
        HStack(spacing: Grid.s) {
            Button { download(e) } label: {
                Label(ByteText.resume(received: got, total: e.bytes), systemImage: "arrow.down")
            }
            .buttonStyle(.appPrimary)
            .disabled(!engine.serverUp)
            Button(Words.t("setup.repick")) { repick = true }.buttonStyle(.appSecondary)
        }
        if case let .failed(why) = engine.downloads[e.id]?.state {
            Banner(text: "\(Words.t("setup.downloadFailed")) \(why)", color: Palette.err) {
                Button(Words.t("action.dismiss")) { engine.dismissDownload(e.id) }.buttonStyle(.appSecondary)
            }
        }
    }

    @ViewBuilder
    private func startStep(_ e: CatalogEntry) -> some View {
        Text(Words.t("setup.starting", ["name": e.title])).font(.display(18)).foregroundStyle(Palette.text).accessibilityAddTraits(.isHeader)
        Text(Words.t("setup.starting.help"))
            .font(.ui(15)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
        if let why = loadError {
            Banner(text: why, color: Palette.err)
            Button(Words.t("action.retry")) {
                actionError = nil
                started = false
                startIfReady()
            }
            .buttonStyle(.appPrimary)
        } else if started, !engine.loading, engine.stopped == .load {
            // Stopped: said, and started again only on a tap.
            Banner(text: StatusWords.stopped(.load), color: Palette.muted)
            Button(Words.t("setup.startAgain")) {
                engine.dismissStopped()
                started = false
                startIfReady()
            }
            .buttonStyle(.appPrimary)
        } else {
            Skeleton(still: reduceMotion)
        }
    }

    /// Why the load did not happen: the request's refusal, or the engine's error after it.
    private var loadError: String? {
        if let actionError { return actionError }
        if started, !engine.loading, engine.info?.state == .error, let why = engine.info?.error, !why.isEmpty { return why }
        return nil
    }

    // MARK: under the sheet

    private var links: some View {
        VStack(spacing: Grid.s) {
            // The pick step offers these two itself, as buttons.
            if step != 1 || chosen == nil {
                Button(Words.t("setup.other.have"), action: importFile)
                Button(Words.t("setup.more")) { nav.setupDismissed = true }
            }
            Button(Words.t("setup.skip")) {
                nav.setupDismissed = true
                nav.open(.chat)
            }
        }
        .font(.ui(14, weight: .medium))
        .foregroundStyle(Palette.accentInk)
        .buttonStyle(.borderless)
        .multilineTextAlignment(.center)
    }

    // MARK: what happens by itself

    private func download(_ e: CatalogEntry) {
        actionError = nil
        repick = false
        nav.setupEntry = e.id
        pick = e.id
        do { try engine.download(e) } catch { actionError = error.localizedDescription }
    }

    /// The download's pace, for the time left: a sample per progress report while it runs.
    private func sample(_ got: Int64?) {
        guard step == 2, let got, got > 0 else {
            if step != 2, !samples.isEmpty { samples = [] }
            return
        }
        samples = ETA.add(samples, .init(at: ProcessInfo.processInfo.systemUptime, received: got))
    }

    /// Step 3 starts by itself: the downloaded model is loaded, once per visit, never over a load
    /// already running.
    private func startIfReady() {
        guard step == 3, !started, !engine.loading, actionError == nil, engine.stopped == nil, row?.state == .onDevice,
              let path = row?.local?.path
        else { return }
        started = true
        nav.setupEntry = nav.setupEntry ?? chosen?.id
        Task {
            do {
                try await engine.load(path)
            } catch {
                started = false
                actionError = error.localizedDescription
            }
        }
    }
}

/// Where the person is on the path: three numbered steps, the current one a filled ink circle, the
/// done ones a green check, the later ones an outlined number.
struct StepsIndicator: View {
    let current: Int
    private let labels = [Words.t("setup.step.machine"), Words.t("setup.step.model"), Words.t("setup.step.download")]

    var body: some View {
        ViewThatFits(in: .horizontal) {
            HStack(spacing: Grid.m) { items }
            VStack(alignment: .leading, spacing: Grid.s) { items }
        }
        .accessibilityElement(children: .combine)
        .accessibilityLabel("\(Words.t("setup.steps")): \(Words.t("machine.step.of", ["n": current, "total": 3])), \(labels[max(0, min(2, current - 1))])")
    }

    private var items: some View {
        ForEach(labels.indices, id: \.self) { i in
            let n = i + 1
            HStack(spacing: 6) {
                ZStack {
                    if n < current {
                        Circle().fill(Palette.ok)
                        Image(systemName: "checkmark").font(.system(size: 11, weight: .bold)).foregroundStyle(Palette.surface)
                    } else if n == current {
                        Circle().fill(Palette.accentFill)
                        Text("\(n)").font(.ui(13, bold: true)).foregroundStyle(Palette.onAccent)
                    } else {
                        Circle().strokeBorder(Palette.lineStrong, lineWidth: Grid.line)
                        Text("\(n)").font(.ui(13)).foregroundStyle(Palette.muted)
                    }
                }
                .frame(width: 24, height: 24)
                Text(labels[i]).font(.ui(14, weight: n == current ? .semibold : .regular))
                    .foregroundStyle(n == current ? Palette.text : Palette.muted)
            }
        }
    }
}

/// A bar standing in for what is on its way, breathing gently unless motion is reduced.
struct Skeleton: View {
    var still = false

    var body: some View {
        TimelineView(.animation(paused: still)) { tl in
            let phase = tl.date.timeIntervalSinceReferenceDate.truncatingRemainder(dividingBy: 2.4) / 2.4
            RoundedRectangle(cornerRadius: Grid.small).fill(Palette.surface2)
                .opacity(still ? 1 : 0.55 + 0.45 * (0.5 + 0.5 * cos(2 * .pi * phase)))
        }
        .frame(height: 10)
        .accessibilityHidden(true)
    }
}
