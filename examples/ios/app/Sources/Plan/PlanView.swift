import BmoeKit
import SwiftUI

/// Machine (docs/screens.md, the plan): what the hardware planner measured on this device and what
/// it decided for the chosen model, read top down as the Android app reads it: the speed, large,
/// and the verdict; the machine as the model moves through it (storage, memory, every device, each
/// in its role's colour); Apply and Measure again; the choices grouped; the command. One layout for every machine and the same one on every
/// front-end: each block is a list of whatever the plan holds, and every word in it is the
/// server's; a code beside a word only picks a colour. The plan itself lives in the engine, which
/// reads it again when a session opens and when a turn ends, so this screen only draws it.
struct PlanView: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var nav: Navigator
    @State private var applying = false
    /// What the last Apply changed, row by row; nil before one.
    @State private var applied: [AppliedChange]?
    /// Why Apply failed; a failed read or measurement is the engine's `planError`.
    @State private var failure: String?
    @State private var copied = false

    private var plan: PlanResult? { engine.plan }
    private var measuring: Bool { engine.measuring }
    /// One banner for whatever went wrong: the request, Apply, or a plan the server could not make.
    private var shownError: String? {
        if let failure { return failure }
        if let e = engine.planError { return e }
        if let p = plan, p.available, !p.error.isEmpty { return p.error }
        return nil
    }

    static let planningDoc = URL(string: "https://github.com/Helldez/BigMoeOnEdge/blob/main/docs/hardware-planning.md")!

    private var planner: Bool { engine.info?.plannerAvailable ?? true }
    /// A model chosen or loaded: there is something to plan for.
    private var chosen: Bool { SettingsForm.loadTargetChosen(engine.params, config: engine.config, info: engine.info) }
    /// The model this screen plans for, by file name: the shown plan's, else the one a load opens.
    private var target: String? {
        SettingsForm.planTarget(plan, params: engine.params, config: engine.config, info: engine.info)
    }
    private var canMeasure: Bool {
        planner && chosen && !measuring && engine.serverUp && !engine.generating && !engine.loading
    }

    var body: some View {
        Page {
            if !planner { Banner(text: "This build does not include the hardware planner.", color: Palette.err) }
            if let target {
                // Which model Measure plans for, said before anything else on the screen.
                HStack(alignment: .firstTextBaseline, spacing: Grid.s) {
                    (Text("For ") + Text(target).font(.ui(15, bold: true)))
                        .font(.ui(15)).foregroundStyle(Palette.text).lineLimit(2)
                    Spacer(minLength: Grid.s)
                    Button("Change") { nav.open(.models) }.buttonStyle(.appSecondary)
                }
            } else if !chosen, !engine.params.isEmpty {
                Text("Choose a model from Models: a plan is for one model on this device.")
                    .font(.ui(15)).foregroundStyle(Palette.muted)
            }
            if let shownError {
                // A failed plan can be measured again from where it is said.
                Banner(text: shownError, color: Palette.err) {
                    if planner { measureButton(primary: false) }
                }
            }
            if measuring || engine.planProgress != nil { PlanProgressCard(progress: engine.planProgress) }
            if let p = plan, p.available, engine.config != nil { autoPlan }
            content
        }
        // The engine reads the plan when it reaches the server, when a session opens and when a turn
        // ends: never a measurement, which on a phone takes a while and must not start on its own.
        // A screen opened before the engine got there asks once.
        .task(id: engine.serverUp) {
            if engine.serverUp, engine.plan == nil { await engine.refreshPlan() }
        }
    }

    @ViewBuilder
    private var content: some View {
        if let p = plan {
            if !p.available {
                Banner(text: p.error.isEmpty ? "No plan." : p.error, color: Palette.err)
                lastApplied
            } else if !p.error.isEmpty {
                lastApplied // the error is in the banner above
            } else if p.none {
                VStack(alignment: .leading, spacing: Grid.s) {
                    Text("Not measured yet.").font(.display(22)).foregroundStyle(Palette.text)
                    Text("Measure this device for \(target ?? "the chosen model"). The probes read "
                        + "storage and run a matmul on every device; on a phone that takes a while.")
                        .font(.ui(15)).foregroundStyle(Palette.muted)
                    Button(measuring ? "Measuring…" : "Measure") { Task { await measure() } }
                        .buttonStyle(.appPrimary).disabled(!canMeasure)
                }
                .card()
                lastApplied
            } else {
                planBody(p)
            }
        } else {
            lastApplied
        }
    }

    /// With nothing measured to show, what the configuration carries from the last applied plan, so
    /// the screen is never empty after a plan has been made.
    @ViewBuilder
    private var lastApplied: some View {
        if let decisions = engine.config?.plan, !decisions.isEmpty {
            SectionTitle("Last applied plan")
            PlanDecisions(decisions: decisions, openSetting: nav.openSetting)
        }
    }

    private var autoPlan: some View {
        Toggle(isOn: Binding(get: { engine.config?.autoPlan ?? false },
                             set: { on in Task { try? await engine.setAutoPlan(on) } }))
        {
            VStack(alignment: .leading, spacing: 2) {
                Text("Plan before every load").font(.ui(15)).foregroundStyle(Palette.text)
                Text("The previous model is unloaded first. Values you set yourself are kept.")
                    .font(.ui(12)).foregroundStyle(Palette.muted)
            }
        }
        .tint(Palette.accent)
        .disabled(!planner || engine.config == nil)
    }

    private func measureButton(primary: Bool) -> some View {
        Button(measuring ? "Measuring…" : "Measure again") { Task { await measure() } }
            .buttonStyle(primary ? .appPrimary : .appSecondary).disabled(!canMeasure)
    }

    @ViewBuilder
    private func planBody(_ p: PlanResult) -> some View {
        if !p.warning.isEmpty { Banner(text: p.warning) }
        summary(p)
        // The machine as the model moves through it, top to bottom: storage, memory, what computes.
        MachineFlow(plan: p, model: target).card()
        actions(p)
        SectionTitle("Choices")
        PlanDecisions(decisions: p.decisions, openSetting: nav.openSetting)
        if !p.args.isEmpty { Fold(title: "Command") { CommandText(text: p.reproduceLine) } }
        // The planner's whole account is copied for a bug report, not shown: every line of it has
        // a worded twin on this screen.
        HStack(spacing: Grid.s) {
            Button(copied ? "Copied" : "Copy diagnostic") {
                UIPasteboard.general.string = p.diagnostic
                copied = true
            }
            .buttonStyle(.appSecondary)
            Text("The command and the planner's whole account, for a bug report.").font(.ui(12)).foregroundStyle(Palette.muted)
        }
        Link("How the planner decides", destination: Self.planningDoc).font(.ui(12)).foregroundStyle(Palette.accentInk)
    }

    /// The speed first and large, once: the figure the screen is about; then the verdict in a sentence.
    private func summary(_ p: PlanResult) -> some View {
        let f = p.figures
        return VStack(alignment: .leading, spacing: Grid.s) {
            if engine.loading {
                // While a model loads, the plan the server holds is the previous session's.
                Text("Loading the model; the plan of this load shows once the session opens. Below: the previous plan.")
                    .font(.ui(13)).foregroundStyle(Palette.muted)
                Badge(text: "From before this load")
            } else if p.fromLastLoad {
                Badge(text: "The loaded model runs this plan", color: Palette.ok)
            } else if p.cached {
                Badge(text: "The last plan measured")
            }
            speed(p, f)
            Text(p.sentence.isEmpty ? "Regime: \(p.regime)" : p.sentence)
                .font(.ui(17)).foregroundStyle(Palette.text).fixedSize(horizontal: false, vertical: true)
            if !p.machine.isEmpty { Text(p.machine).font(.ui(13)).foregroundStyle(Palette.muted) }
            if p.streamingDeclined, !p.declineReason.isEmpty {
                Text(p.declineReason).font(.ui(12)).foregroundStyle(Palette.warn)
            }
            if !p.notApplicable.isEmpty {
                Text("Decided, but not a setting this app can hold: " + p.notApplicable.joined(separator: "; "))
                    .font(.ui(12)).foregroundStyle(Palette.warn)
            }
        }
    }

    @ViewBuilder
    private func speed(_ p: PlanResult, _ f: PlanResult.Figures) -> some View {
        if let rate = f.measuredTokS ?? f.expectedTokS {
            HStack(alignment: .lastTextBaseline, spacing: 10) {
                Text(Self.number(rate)).font(.display(56)).monospacedDigit().foregroundStyle(Palette.text).lineLimit(1)
                Text(f.measuredTokS != nil ? "tokens a second, measured" : "tokens a second, expected")
                    .font(.ui(15)).foregroundStyle(Palette.muted)
            }
            if f.measuredTokS != nil, let c = f.speedCheck {
                // The server's words: a percentage while close, a ratio once far apart.
                HStack(spacing: 6) {
                    Badge(text: c.badge, color: c.ok ? Palette.ok : Palette.warn)
                    Text(c.against).font(.ui(13)).foregroundStyle(Palette.muted)
                }
            } else if f.measuredTokS != nil, let e = f.expectedTokS {
                Text("\(Self.number(e)) tokens a second expected under this plan").font(.ui(13)).foregroundStyle(Palette.muted)
            } else {
                Text(p.fromLastLoad ? "Measured after the first answer" : "Measured after a load")
                    .font(.ui(13)).foregroundStyle(Palette.muted)
            }
        } else {
            Text("No speed yet: it shows here once the model answers.").font(.ui(13)).foregroundStyle(Palette.muted)
        }
        if let shown = f.measuredHitPct ?? f.creditedHitPct {
            VStack(alignment: .leading, spacing: 4) {
                HStack(alignment: .firstTextBaseline) {
                    Text("Cache hits").font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text)
                    Spacer()
                    Text(String(format: "%.0f%%", shown) + (f.measuredHitPct != nil ? " measured" : " credited"))
                        .font(.figure(14)).foregroundStyle(Palette.text)
                }
                Meter(fraction: shown / 100, color: Palette.memory, mark: f.measuredHitPct != nil ? f.creditedHitPct.map { $0 / 100 } : nil)
                if f.measuredHitPct != nil, let credited = f.creditedHitPct {
                    Text(String(format: "The mark is the %.0f%% the plan credited", credited))
                        .font(.ui(12)).foregroundStyle(Palette.muted)
                }
            }
            .padding(.top, 4)
        }
    }

    /// Apply and Measure again, side by side, and what Apply changed.
    private func actions(_ p: PlanResult) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            HStack(spacing: Grid.s) {
                Button(applying ? "Applying…" : "Apply plan") { Task { await apply() } }
                    .buttonStyle(.appPrimary).disabled(applying || measuring)
                measureButton(primary: false)
            }
            Text("Values you set yourself are never changed.").font(.ui(12)).foregroundStyle(Palette.muted)
            if let applied { appliedList(applied) }
            if engine.config?.reloadRequired == true, engine.ready {
                HStack(spacing: Grid.s) {
                    Text("Some applied values need a model reload.").font(.ui(12)).foregroundStyle(Palette.muted)
                    Button("Settings") { nav.open(.settings) }.font(.ui(13)).foregroundStyle(Palette.accentInk).buttonStyle(.borderless)
                }
            }
        }
    }

    /// What Apply changed, each row a way to its setting.
    @ViewBuilder
    private func appliedList(_ changes: [AppliedChange]) -> some View {
        if changes.isEmpty {
            Text("Plan applied: every setting already had the plan's value.").font(.ui(12)).foregroundStyle(Palette.ok)
        } else {
            VStack(alignment: .leading, spacing: 6) {
                Text("Plan applied. \(changes.count == 1 ? "One setting changed" : "\(changes.count) settings changed"):")
                    .font(.ui(12)).foregroundStyle(Palette.ok)
                ForEach(changes) { c in
                    Button { nav.openSetting(c.key) } label: {
                        HStack(alignment: .firstTextBaseline, spacing: 6) {
                            Text(c.label).font(.ui(15)).foregroundStyle(Palette.accentInk).underline()
                            Text(c.from.isEmpty ? "" : c.from).font(.ui(13)).foregroundStyle(Palette.muted)
                            Text("→ \(c.to)").font(.ui(13)).foregroundStyle(Palette.text)
                            Spacer(minLength: 0)
                        }
                        .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                }
            }
        }
    }

    private func measure() async {
        failure = nil
        applied = nil
        await engine.measurePlan()
    }

    private func apply() async {
        applying = true
        applied = nil
        let before = engine.config?.values ?? [:]
        do {
            try await engine.applyPlan()
            applied = AppliedChange.between(before, engine.config?.values ?? [:], params: engine.params)
        } catch {
            failure = error.localizedDescription
        }
        applying = false
    }

    static func number(_ v: Double) -> String { String(format: "%.1f", v) }
}

/// The command line that reproduces the plan, copyable, for a bug report.
private struct CommandText: View {
    let text: String
    @State private var copied = false

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            Text(text).font(.code).foregroundStyle(Palette.text).textSelection(.enabled)
            Button(copied ? "Copied" : "Copy") {
                UIPasteboard.general.string = text
                copied = true
            }
            .buttonStyle(.appSecondary)
        }
    }
}

/// Storage, then memory, then every device, joined by a connector in the colour of the part it
/// leaves. Each part keeps its role's colour (docs/design.md): storage, memory, compute.
private struct MachineFlow: View {
    let plan: PlanResult
    let model: String?

    var body: some View {
        let p = plan
        let hostAt = p.pools.firstIndex { $0.name == "host" } ?? (p.pools.isEmpty ? nil : 0)
        let host = hostAt.map { p.pools[$0] }
        VStack(alignment: .leading, spacing: 0) {
            FlowNode(colour: Palette.storage, title: "Storage", line: model.map { "Holds \($0)" } ?? "Holds the model") {}
            Connector(colour: Palette.storage,
                      caption: p.streamingDeclined ? "The model is read from here once, as it loads."
                          : "The parts of the model not in memory are read from here while it writes.")
            FlowNode(colour: Palette.memory,
                     title: host.map { $0.capBytes > 0 ? "Memory, \(Bytes.label($0.capBytes))" : $0.label } ?? "Memory",
                     line: host?.estimated == true ? "An even share of the devices' sum" : "",
                     figure: p.figures.heldBytes.map { Bytes.label($0) }, unit: "held")
            {
                if let host { PoolBar(pool: host, titled: false) }
                ForEach(p.pools.indices.filter { $0 != hostAt }, id: \.self) {
                    PoolBar(pool: p.pools[$0], titled: true)
                }
            }
            if !p.devices.isEmpty || !p.devicesNoneText.isEmpty {
                Connector(colour: Palette.memory,
                          caption: p.lanes.map { "\($0.label) on \($0.on.joined(separator: " and "))" }.joined(separator: ", "))
                let scale = max(1, p.devices.map(\.promptRatio).max() ?? 1)
                VStack(alignment: .leading, spacing: 12) {
                    ForEach(p.devices.indices, id: \.self) { DeviceNode(device: p.devices[$0], scale: scale) }
                }
                if !p.devicesNoneText.isEmpty {
                    Text(p.devicesNoneText).font(.ui(12)).foregroundStyle(Palette.muted).padding(.leading, 22).padding(.top, 6)
                }
            }
        }
    }
}

/// One part of the machine: its role's square, its name and a line, a figure at the end, and what
/// it holds under it. A device the run does not use is faded and its square takes the strong line.
private struct FlowNode<Content: View>: View {
    let colour: Color
    let title: String
    var line = ""
    var figure: String?
    var unit = ""
    var faded = false
    @ViewBuilder var content: Content

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .center, spacing: 10) {
                RoundedRectangle(cornerRadius: 3).fill(faded ? Palette.lineStrong : colour).frame(width: 12, height: 12)
                VStack(alignment: .leading, spacing: 1) {
                    Text(title).font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text)
                    if !line.isEmpty { Text(line).font(.ui(12)).foregroundStyle(Palette.muted) }
                }
                Spacer(minLength: Grid.s)
                if let figure {
                    HStack(alignment: .lastTextBaseline, spacing: 4) {
                        Text(figure).font(.display(20)).monospacedDigit().foregroundStyle(Palette.text)
                        if !unit.isEmpty { Text(unit).font(.ui(12)).foregroundStyle(Palette.muted) }
                    }
                }
            }
            VStack(alignment: .leading, spacing: 6) { content }.padding(.leading, 22)
        }
        .opacity(faded ? 0.55 : 1)
    }
}

/// The line from one part down to the next, in the colour of the part it leaves, with what moves along it.
private struct Connector: View {
    let colour: Color
    var caption = ""

    var body: some View {
        HStack(alignment: .center, spacing: 10) {
            Capsule().fill(colour).frame(width: 3).padding(.vertical, 3).frame(width: 12)
            if !caption.isEmpty {
                Text(caption).font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
                    .padding(.vertical, 6)
            }
            Spacer(minLength: 0)
        }
        .frame(minHeight: 28)
    }
}

/// One memory pool as one bar: every row held for the run a run in memory's colour, parted by a
/// gap, then what is free, against the larger of what the process may hold and the sum. Memory
/// keeps one colour: the parts are told apart by their gaps and their rows, not by hue. A row held
/// in turn with the cache is a sentence, not a segment.
private struct PoolBar: View {
    let pool: PlanResult.Pool
    var titled = true

    var body: some View {
        let held = pool.rows.filter { !$0.inTurn }
        let sum = held.reduce(Int64(0)) { $0 + $1.bytes }
        let whole = max(1, max(pool.capBytes, sum))
        let free = whole - sum
        VStack(alignment: .leading, spacing: 6) {
            if titled {
                HStack(alignment: .firstTextBaseline) {
                    Text(pool.label + (pool.estimated ? " (an even share of the devices' sum)" : ""))
                        .font(.ui(14)).foregroundStyle(Palette.text)
                    Spacer()
                    if pool.capBytes > 0 {
                        Text("of " + Bytes.label(pool.capBytes)).font(.ui(13)).foregroundStyle(Palette.muted)
                    }
                }
            }
            GeometryReader { g in
                let gaps = CGFloat(max(0, held.count - (free > 0 ? 0 : 1))) * 2
                let room = max(0, g.size.width - gaps)
                HStack(spacing: 2) {
                    ForEach(held.indices, id: \.self) { i in
                        RoundedRectangle(cornerRadius: 1).fill(Palette.memory)
                            .frame(width: room * Double(held[i].bytes) / Double(whole))
                    }
                    if free > 0 { RoundedRectangle(cornerRadius: 1).fill(Palette.surface2) }
                }
            }
            .frame(height: 12)
            ForEach(held.indices, id: \.self) { i in
                HStack(spacing: Grid.s) {
                    Text(held[i].label).font(.ui(13)).foregroundStyle(Palette.text)
                    Spacer()
                    if held[i].locked { Badge(text: "locked") }
                    Text(Bytes.label(held[i].bytes)).font(.figure(13)).foregroundStyle(Palette.text)
                }
            }
            if free > 0 {
                HStack(spacing: Grid.s) {
                    Text("Free").font(.ui(13)).foregroundStyle(Palette.muted)
                    Spacer()
                    Text(Bytes.label(free)).font(.figure(13)).foregroundStyle(Palette.muted)
                }
            }
            ForEach(pool.rows.filter(\.inTurn).indices, id: \.self) { i in
                let r = pool.rows.filter(\.inTurn)[i]
                Text("\(r.label): \(Bytes.label(r.bytes)) borrowed from the expert cache while a prompt runs, given back after.")
                    .font(.ui(12)).foregroundStyle(Palette.muted)
            }
        }
    }
}

/// A device as a compute part of the flow: its prompt rate as a bar scaled to the fastest, its
/// badge in the server's words coloured by its state alone, and why.
private struct DeviceNode: View {
    let device: PlanResult.Device
    let scale: Double

    var body: some View {
        let used = device.status == "used"
        FlowNode(colour: Palette.compute, title: device.name,
                 line: !device.description.isEmpty && device.description != device.name ? device.description : "",
                 faded: !used)
        {
            HStack(spacing: Grid.s) {
                Meter(fraction: device.promptRatio > 0 ? max(0.02, device.promptRatio / scale) : 0,
                      color: used ? Palette.compute : Palette.lineStrong)
                Badge(text: device.badge, color: colour)
            }
            if !device.rateText.isEmpty { Text(device.rateText).font(.ui(12)).foregroundStyle(Palette.text) }
            if !device.why.isEmpty { Text(device.why).font(.ui(12)).foregroundStyle(Palette.muted) }
        }
    }

    private var colour: Color {
        switch device.status {
        case "used": return Palette.ok
        case "refused", "unusable": return Palette.err
        default: return Palette.muted
        }
    }
}

/// The three groups: the settings the plan decided, open; the ones it left and the notes, folded,
/// each with a count and a line on what it holds.
struct PlanDecisions: View {
    let decisions: [PlanDecision]
    /// Settings, landed on the row of a knob.
    var openSetting: (String) -> Void

    var body: some View {
        let g = PlanDecision.grouped(decisions)
        if !g.set.isEmpty {
            Fold(title: "Set by the plan", count: g.set.count, open: true) { rows(g.set) }
        }
        if !g.kept.isEmpty {
            Fold(title: "Left as is", count: g.kept.count, hint: "Settings the plan looked at and left as they were.") {
                rows(g.kept)
            }
        }
        if !g.notes.isEmpty {
            Fold(title: "Notes", count: g.notes.count, hint: "What the plan measured and weighed. None of these is a setting.") {
                rows(g.notes)
            }
        }
    }

    // Keyed by position: a knob can carry several decisions (a note topic can recur).
    private func rows(_ list: [PlanDecision]) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            ForEach(list.indices, id: \.self) { DecisionRow(decision: list[$0], openSetting: openSetting) }
        }
    }
}

/// One decision: its label, value and source; on a tap the one-line brief, the full reason behind
/// Why, and the way to the setting.
private struct DecisionRow: View {
    let decision: PlanDecision
    var openSetting: (String) -> Void
    @State private var open = false
    @State private var why = false

    var body: some View {
        let d = decision
        VStack(alignment: .leading, spacing: 6) {
            Button { open.toggle() } label: {
                HStack(alignment: .center, spacing: Grid.s) {
                    VStack(alignment: .leading, spacing: 1) {
                        Text(d.title).font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text).multilineTextAlignment(.leading)
                        Text(Self.sourceWords(d.source)).font(.ui(12))
                            .foregroundStyle(d.source == "unprobed" ? Palette.warn : Palette.muted)
                    }
                    Spacer(minLength: Grid.s)
                    if !d.shownValue.isEmpty {
                        Text(d.shownValue).font(.figure(15, weight: .semibold)).foregroundStyle(Palette.text)
                            .multilineTextAlignment(.trailing)
                    }
                    Image(systemName: "chevron.down").font(.caption.bold())
                        .rotationEffect(.degrees(open ? 180 : 0))
                        .foregroundStyle(Palette.muted)
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            if open {
                VStack(alignment: .leading, spacing: 6) {
                    Text(d.brief.isEmpty ? d.reason : d.brief).font(.ui(15)).foregroundStyle(Palette.text)
                        .fixedSize(horizontal: false, vertical: true)
                    if !d.brief.isEmpty, d.brief != d.reason, !d.reason.isEmpty {
                        Button { why.toggle() } label: {
                            HStack(spacing: 4) {
                                Text("Why").font(.ui(13, bold: true)).foregroundStyle(Palette.accentInk)
                                Image(systemName: "chevron.down").font(.caption2.bold()).foregroundStyle(Palette.accentInk)
                                    .rotationEffect(.degrees(why ? 180 : 0))
                            }
                        }
                        .buttonStyle(.plain)
                        if why {
                            Text(d.reason).font(.ui(12)).foregroundStyle(Palette.muted)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                    }
                    // The setting itself: its card and fold opened, the field focused.
                    if !d.label.isEmpty, d.group != "notes" {
                        Button("Open \(d.title) in Settings") { openSetting(d.knob) }.buttonStyle(.appSecondary)
                    }
                }
            }
        }
        .padding(.vertical, Grid.s)
    }

    /// Where a value came from, in words (the web UI's Machine words).
    static func sourceWords(_ s: String) -> String {
        switch s {
        case "measured": return "Measured here"
        case "derived": return "Worked out"
        case "policy": return "Rule"
        case "operator": return "Your setting"
        case "unprobed": return "Not measured yet"
        default: return s
        }
    }
}

/// A measurement in progress, in the server's words: the stages done, the one running, how many to
/// go. Before the first event it says only that it is measuring. Models shows it during a load too.
struct PlanProgressCard: View {
    let progress: PlanProgress?
    @State private var done: [String] = []
    @State private var last = ""

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("Measuring this device").font(.display(18)).foregroundStyle(Palette.text)
            Meter(fraction: progress?.fraction ?? 0, height: 10)
            ForEach(done, id: \.self) { step(state: "done", colour: Palette.ok, label: $0) }
            if let p = progress {
                step(state: "running", colour: Palette.accent, label: p.label)
                if p.left > 0 { step(state: "next", colour: Palette.muted, label: "\(p.left) more") }
            }
        }
        .card()
        .onAppear { follow(progress) }
        .onChange(of: progress) { follow($0) }
    }

    private func follow(_ p: PlanProgress?) {
        guard let p else { return }
        if p.index == 0 { done = [] }
        if !last.isEmpty, last != p.label, !done.contains(last) { done.append(last) }
        last = p.label
    }

    private func step(state: String, colour: Color, label: String) -> some View {
        HStack(spacing: 10) {
            Badge(text: state, color: colour).frame(minWidth: 80, alignment: .leading)
            Text(label).font(.ui(15)).foregroundStyle(Palette.text)
        }
    }
}

/// Binary units, as the web UI and the Android app show them, so a figure reads the same on all three.
enum Bytes {
    static func label(_ bytes: Int64) -> String {
        let units = ["B", "KiB", "MiB", "GiB", "TiB"]
        var v = Double(bytes)
        var u = 0
        while v >= 1024, u < units.count - 1 {
            v /= 1024
            u += 1
        }
        return String(format: u == 0 || v >= 100 ? "%.0f %@" : "%.1f %@", v, units[u])
    }
}
