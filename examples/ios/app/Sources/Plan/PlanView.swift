import BmoeKit
import SwiftUI

/// Machine (docs/screens.md, the plan): what the hardware planner measured on this device and what
/// it decided for the chosen model, read top down as the Android app reads it: the verdict; Measure
/// again and Apply; the machine as the model moves through it on the mat (storage, memory, the
/// devices in use, each on its picture's plate in its role's colour, and the speed, large), the
/// devices left out folded under it; the choices as a walk through the machine's parts; the command. One layout for every machine and the same one on every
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
        ScrollViewReader { proxy in
            page
                // A link to a row about how this machine runs the model lands on its step.
                .onChange(of: nav.machineTarget) { _ in landStep(proxy) }
                .onAppear { landStep(proxy) }
        }
    }

    /// Once the walk has opened the step a link points at, the step is scrolled into view.
    private func landStep(_ proxy: ScrollViewProxy) {
        guard nav.machineTarget != nil, plan?.available == true else { return }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) {
            withAnimation { proxy.scrollTo(MachineWalkView.stepAnchor, anchor: .top) }
        }
    }

    private var page: some View {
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
        actions(p)
        // The machine as the model moves through it, top to bottom, on the mat: storage, memory, the
        // devices that compute, the speed. The devices the run leaves out fold below it.
        MachineMat(plan: p)
        let others = p.devices.filter { $0.status != "used" }
        if !others.isEmpty { OtherDevices(devices: others) }
        WhyThisPlan(plan: p)
        hits(p.figures)
        SectionTitle(ScreenWords.choices)
        Text(ScreenWords.choicesHint)
            .font(.ui(13)).foregroundStyle(Palette.muted)
        MachineWalkView(plan: p)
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

    /// The verdict in a sentence, above the mat whose last part is the speed.
    private func summary(_ p: PlanResult) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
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

    /// The cache hit rate: measured with a mark at the credited one, or the credited one alone.
    @ViewBuilder
    private func hits(_ f: PlanResult.Figures) -> some View {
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
        }
    }

    /// Measure again and Apply, side by side, and what Apply changed.
    private func actions(_ p: PlanResult) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            HStack(spacing: Grid.s) {
                measureButton(primary: false)
                Button(applying ? ScreenWords.applying : ScreenWords.applyPlan) { Task { await apply() } }
                    .buttonStyle(.appPrimary).disabled(applying || measuring)
            }
            Text(ScreenWords.applyHelp).font(.ui(12)).foregroundStyle(Palette.muted)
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
                            // The label keeps its width: a long value wraps beside it, never the label.
                            Text(c.label).font(.ui(15)).foregroundStyle(Palette.accentInk).underline().layoutPriority(1)
                            Text("\(c.from) → \(c.to)").font(.ui(13)).foregroundStyle(Palette.text)
                                .frame(maxWidth: .infinity, alignment: .trailing).multilineTextAlignment(.trailing)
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
            // Applying is using: the server loads the plan's model when it needs to.
            try await engine.applyPlan(load: true)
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

/// The plates the machine's parts lie on and where the connectors run: down the plates' middle.
private enum MatSize {
    static let plate = CGSize(width: 96, height: 64)
    static let smallPlate = CGSize(width: 56, height: 38)
    static let corner: CGFloat = 6
}

/// The cutting mat the machine's parts lie on, as the web UI draws it (ui/src/app.css, `.mat`): a
/// hairline every 16 points, a firmer one every 80, ruler ticks along the top and the left, all in
/// the line colour, so the mat holds in every palette.
private struct MatGrid: View {
    var body: some View {
        Canvas { ctx, size in
            func lines(major: Bool) -> Path {
                var p = Path()
                var x: CGFloat = 0
                while x <= size.width {
                    if (Int(x) % 80 == 0) == major { p.move(to: CGPoint(x: x, y: 0)); p.addLine(to: CGPoint(x: x, y: size.height)) }
                    x += 16
                }
                var y: CGFloat = 0
                while y <= size.height {
                    if (Int(y) % 80 == 0) == major { p.move(to: CGPoint(x: 0, y: y)); p.addLine(to: CGPoint(x: size.width, y: y)) }
                    y += 16
                }
                return p
            }
            var ticks = Path()
            var x: CGFloat = 0
            while x <= size.width {
                ticks.move(to: CGPoint(x: x, y: 0)); ticks.addLine(to: CGPoint(x: x, y: Int(x) % 80 == 0 ? 10 : 5))
                x += 16
            }
            var y: CGFloat = 0
            while y <= size.height {
                ticks.move(to: CGPoint(x: 0, y: y)); ticks.addLine(to: CGPoint(x: Int(y) % 80 == 0 ? 10 : 5, y: y))
                y += 16
            }
            ctx.stroke(lines(major: false), with: .color(Palette.line.opacity(0.55)), lineWidth: 0.5)
            ctx.stroke(lines(major: true), with: .color(Palette.line), lineWidth: 1)
            ctx.stroke(ticks, with: .color(Palette.line), lineWidth: 1)
        }
        .allowsHitTesting(false)
    }
}

/// Words on the mat sit on a wash of the ground, so the grid does not run through them.
private extension View {
    func onMat() -> some View { padding(.horizontal, 2).background(Palette.bg.opacity(0.8)) }
}

/// A part's picture on its plate: the drawing in the text's ink, or an empty plate for a picture
/// this app does not carry (a photograph, a drawing added after this build).
private struct Plate: View {
    let picture: PlanResult.Picture?
    var size = MatSize.plate
    var faded = false

    var body: some View {
        let shape = RoundedRectangle(cornerRadius: 3)
        Canvas { ctx, box in
            guard let name = picture?.name, let d = DevicePictures.all[name] else { return }
            let inset = box.insetBy(fraction: 0.06)
            let s = min(inset.width / d.box.width, inset.height / d.box.height)
            ctx.translateBy(x: inset.minX + (inset.width - d.box.width * s) / 2 - d.box.minX * s,
                            y: inset.minY + (inset.height - d.box.height * s) / 2 - d.box.minY * s)
            ctx.scaleBy(x: s, y: s)
            ctx.fill(d.fill, with: .color(Palette.text))
            ctx.stroke(d.stroke, with: .color(Palette.text),
                       style: StrokeStyle(lineWidth: d.lineWidth, lineCap: d.lineCap, lineJoin: .miter))
        }
        .opacity(faded ? 0.6 : 1)
        .frame(width: size.width, height: size.height)
        .background(shape.fill(Palette.surface))
        .overlay(shape.stroke(Palette.lineStrong, lineWidth: 1))
        .accessibilityElement()
        .accessibilityLabel(picture?.alt ?? "")
        .accessibilityHidden(picture?.alt.isEmpty ?? true)
    }
}

private extension CGSize {
    func insetBy(fraction f: CGFloat) -> CGRect {
        CGRect(origin: .zero, size: self).insetBy(dx: width * f, dy: height * f)
    }
}

/// A role's key: its colour with an edge, so a light one still holds its square on the paper.
private struct RoleKey: View {
    let colour: Color
    var body: some View {
        RoundedRectangle(cornerRadius: 1).fill(colour).frame(width: 10, height: 10)
            .overlay(RoundedRectangle(cornerRadius: 1).stroke(Palette.shadow.opacity(0.3), lineWidth: 1))
    }
}

/// Storage, then memory, then every device the run uses, then the speed, on the mat, joined by
/// connectors in the colour of the part they leave. Each part keeps its role's colour
/// (docs/design.md): storage, memory, compute.
private struct MachineMat: View {
    let plan: PlanResult
    @State private var memoryOpen = false

    var body: some View {
        let p = plan
        let f = p.figures
        let hostAt = p.pools.firstIndex { $0.name == "host" } ?? (p.pools.isEmpty ? nil : 0)
        let pool = hostAt.map { p.pools[$0] }
        let held = f.heldBytes.map { Bytes.label($0) }
        let used = p.devices.filter { $0.status == "used" }
        VStack(alignment: .leading, spacing: 0) {
            MatPart(colour: Palette.storage, picture: p.host?.storagePicture, title: "Storage",
                    figure: f.storageGbs.map { String(format: "%.1f", $0) }, unit: "GB/s",
                    sub: p.modelFileBytes > 0 ? "Holds the model, \(Bytes.label(p.modelFileBytes))" : "Holds the model",
                    out: Palette.storage) {}
            MatConnector(colour: Palette.storage,
                         caption: p.streamingDeclined ? "The model is read from here once, as it loads."
                             : "The parts of the model not in memory are read from here while it writes.")
            MatPart(colour: Palette.memory, picture: p.host?.memoryPicture,
                    title: pool.map { $0.capBytes > 0 ? "Memory, \(Bytes.label($0.capBytes))" : $0.label } ?? "Memory",
                    figure: held.map { String($0.split(separator: " ").first ?? "") },
                    unit: held.map { "\($0.split(separator: " ").last ?? "") held" } ?? "",
                    sub: pool?.estimated == true ? "An even share of the devices' sum" : "",
                    open: p.pools.isEmpty ? nil : $memoryOpen,
                    // Opened, the memory's rows come between, as the words that no device is used do.
                    out: (memoryOpen && !p.pools.isEmpty) || (used.isEmpty && !p.devicesNoneText.isEmpty) ? nil : Palette.memory)
            {
                if let pool { PoolBar(pool: pool) }
            }
            // What the memory holds, row by row, on a tap: closed, the bar says enough.
            if memoryOpen, !p.pools.isEmpty {
                VStack(alignment: .leading, spacing: 10) {
                    if let pool { PoolRows(pool: pool) }
                    ForEach(p.pools.indices.filter { $0 != hostAt }, id: \.self) { i in
                        let other = p.pools[i]
                        VStack(alignment: .leading, spacing: 6) {
                            HStack(alignment: .firstTextBaseline) {
                                Text(other.label + (other.estimated ? " (an even share of the devices' sum)" : ""))
                                    .font(.ui(14)).foregroundStyle(Palette.text)
                                Spacer()
                                if other.capBytes > 0 {
                                    Text("of " + Bytes.label(other.capBytes)).font(.ui(13)).foregroundStyle(Palette.muted)
                                }
                            }
                            PoolBar(pool: other)
                            PoolRows(pool: other)
                        }
                    }
                }
                .padding(.horizontal, 10).padding(.vertical, 8)
                .background(RoundedRectangle(cornerRadius: 3).fill(Palette.surface.opacity(0.92)))
                .padding(.top, 8)
            }
            if used.isEmpty {
                if !p.devicesNoneText.isEmpty {
                    Text(p.devicesNoneText).font(.ui(12)).foregroundStyle(Palette.muted).onMat().padding(.top, 8)
                }
                MatConnector(colour: Palette.memory)
            } else {
                MatConnector(colour: Palette.memory,
                             caption: p.lanes.map { "\($0.label) on \($0.on.joined(separator: " and "))" }.joined(separator: ", "))
                ForEach(used.indices, id: \.self) { i in
                    let d = used[i]
                    if i > 0 { MatConnector(colour: Palette.memory) }
                    MatPart(colour: Palette.compute, picture: d.picture, title: d.description.isEmpty ? d.name : d.description,
                            note: !d.description.isEmpty && d.description != d.name ? d.name : "",
                            out: i < used.count - 1 ? Palette.memory : Palette.compute)
                    {
                        if !d.badge.isEmpty { JobBadge(text: d.badge) }
                        if !d.rateText.isEmpty { Text(d.rateText).font(.ui(12)).foregroundStyle(Palette.text).onMat() }
                        if !d.why.isEmpty {
                            Text(d.why).font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true).onMat()
                        }
                    }
                }
                MatConnector(colour: Palette.compute)
            }
            MatSpeed(figures: f, fromLastLoad: p.fromLastLoad)
        }
        .padding(.horizontal, 14).padding(.top, 16).padding(.bottom, 12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(MatGrid())
        .background(Palette.bg)
        .clipShape(RoundedRectangle(cornerRadius: MatSize.corner))
        .overlay(RoundedRectangle(cornerRadius: MatSize.corner).stroke(Palette.lineStrong, lineWidth: 1))
    }
}

/// One part of the machine on the mat: its picture on a plate, then its role's key and name, the
/// one figure it is known by set large with its unit small, a line, and what it holds. With `open`
/// it opens on a tap, which a chevron says.
private struct MatPart<Content: View>: View {
    let colour: Color
    let picture: PlanResult.Picture?
    let title: String
    var note = ""
    var figure: String?
    var unit = ""
    var sub = ""
    var open: Binding<Bool>?
    /// The line the part is left by: from the plate's foot down the rest of the row, so it meets the
    /// connector below with no gap. Nil where words, not a line, follow the part.
    var out: Color?
    @ViewBuilder var content: Content

    var body: some View {
        let row = HStack(alignment: .top, spacing: 12) {
            VStack(spacing: 0) {
                Plate(picture: picture)
                if let out { Rectangle().fill(out).frame(width: 4).frame(maxHeight: .infinity) }
            }
            .frame(width: MatSize.plate.width)
            VStack(alignment: .leading, spacing: 3) {
                HStack(alignment: .center, spacing: 6) {
                    RoleKey(colour: colour)
                    // foregroundColor: a Text joined to a Text keeps its colour only that way before iOS 17.
                    (Text(title).font(.ui(15, weight: .bold)).foregroundColor(Palette.text)
                        + Text(note.isEmpty ? "" : "  \(note)").font(.ui(13)).foregroundColor(Palette.muted))
                        .onMat()
                    if let open {
                        Spacer(minLength: 0)
                        Image(systemName: "chevron.down").font(.caption.bold())
                            .rotationEffect(.degrees(open.wrappedValue ? 180 : 0))
                            .foregroundStyle(Palette.muted)
                    }
                }
                if let figure {
                    HStack(alignment: .lastTextBaseline, spacing: 4) {
                        Text(figure).font(.display(26, weight: 800)).monospacedDigit().foregroundStyle(Palette.text)
                        if !unit.isEmpty { Text(unit).font(.ui(13)).foregroundStyle(Palette.muted) }
                    }
                    .onMat()
                }
                if !sub.isEmpty { Text(sub).font(.ui(12)).foregroundStyle(Palette.muted).onMat() }
                content
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        // As tall as its words, no taller: the rail under the plate fills exactly that.
        .fixedSize(horizontal: false, vertical: true)
        if let open {
            Button {
                withAnimation(.easeInOut(duration: 0.15)) { open.wrappedValue.toggle() }
            } label: { row.contentShape(Rectangle()) }
                .buttonStyle(.plain)
                .accessibilityHint(open.wrappedValue ? "Hides what the memory holds" : "Shows what the memory holds")
        } else {
            row
        }
    }
}

/// The line from one part down to the next, under the plates' middle, in the colour of the part it
/// leaves, with what moves along it.
private struct MatConnector: View {
    let colour: Color
    var caption = ""

    var body: some View {
        HStack(alignment: .center, spacing: 12) {
            // Square ends: a part's rail and this line read as one.
            Rectangle().fill(colour).frame(width: 4).frame(width: MatSize.plate.width)
            if !caption.isEmpty {
                Text(caption).font(.ui(12, weight: .semibold)).foregroundStyle(Palette.text)
                    .fixedSize(horizontal: false, vertical: true).onMat().padding(.vertical, 6)
            }
            Spacer(minLength: 0)
        }
        .frame(minHeight: 30)
    }
}

/// A job the device does in this run: the compute key and its words in ink, not a state's colour
/// (the web UI's `job` badge).
private struct JobBadge: View {
    let text: String
    var body: some View {
        HStack(spacing: 5) {
            RoundedRectangle(cornerRadius: 1).fill(Palette.compute).frame(width: 8, height: 8)
            Text(text).font(.ui(12)).foregroundStyle(Palette.text)
        }
        .padding(.horizontal, 7).padding(.vertical, 2)
        .background(RoundedRectangle(cornerRadius: 4).fill(Palette.surface2))
    }
}

/// The figure the screen is about, at the mat's foot: tokens a second, measured once the model
/// answered, else expected, with the server's words comparing the two.
private struct MatSpeed: View {
    let figures: PlanResult.Figures
    let fromLastLoad: Bool

    var body: some View {
        let f = figures
        if let rate = f.measuredTokS ?? f.expectedTokS {
            VStack(alignment: .leading, spacing: 6) {
                HStack(alignment: .lastTextBaseline, spacing: 12) {
                    Readout(value: PlanView.number(rate), size: 60)
                    Text(f.measuredTokS != nil ? "tokens a second\non the last answer" : "tokens a second,\nexpected")
                        .font(.ui(13)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true).onMat()
                }
                if f.measuredTokS != nil, let c = f.speedCheck {
                    // The server's words: a percentage while close, a ratio once far apart.
                    HStack(spacing: 6) {
                        Badge(text: c.badge, color: c.ok ? Palette.ok : Palette.warn)
                        Text(c.against).font(.ui(13)).foregroundStyle(Palette.muted).onMat()
                    }
                } else if f.measuredTokS != nil, let e = f.expectedTokS {
                    Text("\(PlanView.number(e)) tokens a second expected under this plan").font(.ui(13)).foregroundStyle(Palette.muted).onMat()
                } else {
                    Text(fromLastLoad ? "Measured after the first answer" : "Measured after a load")
                        .font(.ui(13)).foregroundStyle(Palette.muted).onMat()
                }
            }
        } else {
            Text("No speed yet: it shows here once the model answers.").font(.ui(13)).foregroundStyle(Palette.muted).onMat()
        }
    }
}

/// The one measured figure in the dot-matrix face (docs/design.md, "Type"). The face draws a point
/// as a five-dot cross that reads as a plus, so the point is one cell of the matrix on the digits'
/// bottom row, as the web UI's Readout draws it; read whole by VoiceOver.
private struct Readout: View {
    let value: String
    let size: CGFloat

    var body: some View {
        let parts = value.split(separator: ".", omittingEmptySubsequences: false).map(String.init)
        HStack(alignment: .lastTextBaseline, spacing: 0) {
            ForEach(parts.indices, id: \.self) { i in
                if i > 0 {
                    Rectangle().fill(Palette.text).frame(width: size * 0.085, height: size * 0.085)
                        .padding(.horizontal, size * 0.06)
                        .alignmentGuide(.lastTextBaseline) { $0[.bottom] }
                }
                Text(parts[i]).font(.readout(size)).monospacedDigit().foregroundStyle(Palette.text).lineLimit(1)
            }
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(value)
    }
}

/// The devices the run leaves out, folded under the mat: each its plate, faded, its words and its
/// badge; why on a tap.
private struct OtherDevices: View {
    let devices: [PlanResult.Device]
    @State private var open = false

    var body: some View {
        let shape = RoundedRectangle(cornerRadius: MatSize.corner)
        VStack(alignment: .leading, spacing: 0) {
            Button {
                withAnimation(.easeInOut(duration: 0.15)) { open.toggle() }
            } label: {
                HStack(spacing: Grid.s) {
                    Text("Other devices").font(.ui(15, weight: .bold)).foregroundStyle(Palette.text)
                    Spacer()
                    Text("\(devices.count) not used").font(.ui(13)).foregroundStyle(Palette.muted)
                    Image(systemName: "chevron.down").font(.caption.bold())
                        .rotationEffect(.degrees(open ? 180 : 0)).foregroundStyle(Palette.muted)
                }
                .padding(.horizontal, 14).frame(minHeight: 48).contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            if open {
                ForEach(devices.indices, id: \.self) { i in
                    Rectangle().fill(Palette.line).frame(height: 1)
                    OtherDeviceRow(device: devices[i])
                }
            }
        }
        .background(shape.fill(Palette.surface))
        .overlay(shape.stroke(Palette.lineStrong, lineWidth: 1))
    }
}

private struct OtherDeviceRow: View {
    let device: PlanResult.Device
    @State private var why = false

    var body: some View {
        let d = device
        let line = [d.description != d.name ? d.description : "", d.rateText].filter { !$0.isEmpty }.joined(separator: ", ")
        Button { why.toggle() } label: {
            VStack(alignment: .leading, spacing: 6) {
                HStack(spacing: 10) {
                    Plate(picture: d.picture, size: MatSize.smallPlate, faded: true).opacity(0.75)
                    VStack(alignment: .leading, spacing: 1) {
                        Text(d.name).font(.ui(14, weight: .bold)).foregroundStyle(Palette.text)
                        if !line.isEmpty { Text(line).font(.ui(12)).foregroundStyle(Palette.muted) }
                    }
                    Spacer(minLength: Grid.s)
                    if !d.badge.isEmpty { Badge(text: d.badge, color: colour) }
                }
                if why, !d.why.isEmpty {
                    Text(d.why).font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
                }
            }
            .padding(.horizontal, 14).padding(.vertical, 8)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .disabled(d.why.isEmpty)
    }

    /// A badge's colour, from the device's state alone; its words are the server's.
    private var colour: Color {
        switch device.status {
        case "used": return Palette.ok
        case "refused", "unusable": return Palette.err
        default: return Palette.muted
        }
    }
}

/// One memory pool as one bar: every row held for the run a run in memory's colour, parted by a
/// gap, then what is free, against the larger of what the process may hold and the sum. Memory
/// keeps one colour: the parts are told apart by their gaps and their rows (on a tap), not by hue.
private struct PoolBar: View {
    let pool: PlanResult.Pool

    var body: some View {
        let held = pool.rows.filter { !$0.inTurn }
        let sum = held.reduce(Int64(0)) { $0 + $1.bytes }
        let whole = max(1, max(pool.capBytes, sum))
        let free = whole - sum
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
        .frame(height: 10)
        .padding(.top, 4)
    }
}

/// A pool's rows: what each holds, locked or not, what stays free, and what a prompt borrows.
private struct PoolRows: View {
    let pool: PlanResult.Pool

    var body: some View {
        let held = pool.rows.filter { !$0.inTurn }
        let sum = held.reduce(Int64(0)) { $0 + $1.bytes }
        let free = max(pool.capBytes, sum) - sum
        let lent = pool.rows.filter(\.inTurn)
        VStack(alignment: .leading, spacing: 4) {
            ForEach(held.indices, id: \.self) { i in
                if i > 0 { Rectangle().fill(Palette.line).frame(height: 1) }
                HStack(spacing: Grid.s) {
                    Text(held[i].label).font(.ui(13)).foregroundStyle(Palette.text)
                    if held[i].locked { Badge(text: "locked") }
                    Spacer()
                    Text(Bytes.label(held[i].bytes)).font(.mono(13)).foregroundStyle(Palette.text)
                }
            }
            if free > 0 {
                if !held.isEmpty { Rectangle().fill(Palette.line).frame(height: 1) }
                HStack(spacing: Grid.s) {
                    Text("Free").font(.ui(13)).foregroundStyle(Palette.muted)
                    Spacer()
                    Text(Bytes.label(free)).font(.mono(13)).foregroundStyle(Palette.muted)
                }
            }
            ForEach(lent.indices, id: \.self) { i in
                Text("\(lent[i].label): \(Bytes.label(lent[i].bytes)) borrowed from the expert cache while a prompt runs, given back after.")
                    .font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
            }
        }
    }
}

/// The three groups: the settings the plan decided, open; the ones it left and the notes, folded,
/// each with a count and a line on what it holds.
/// Why the plan is what it is, in the order the planner reasons (the web UI's "Why this plan"): the
/// memory free, the model against it, and what follows. Each line is the server's own words; the
/// speed that comes of it is the mat's last part, just above.
private struct WhyThisPlan: View {
    let plan: PlanResult

    var body: some View {
        let regime = plan.decisions.first { $0.knob == "regime" }
        Fold(title: ScreenWords.whyPlan, open: true) {
            VStack(alignment: .leading, spacing: Grid.s) {
                if let h = plan.host, h.memoryTotal > 0 {
                    step(ScreenWords.storyMemory, "\(Bytes.label(h.holdable)) of \(Bytes.label(h.memoryTotal))", h.text)
                    arrow
                }
                if plan.modelFileBytes > 0 {
                    step(ScreenWords.storyModel, Bytes.label(plan.modelFileBytes), plan.modelSizeText)
                    arrow
                }
                step(ScreenWords.storySo, plan.sentence.isEmpty ? plan.regime : plan.sentence, regime?.brief ?? "")
            }
        }
    }

    private var arrow: some View {
        Image(systemName: "arrow.down").font(.caption).foregroundStyle(Palette.muted)
    }

    private func step(_ title: String, _ figure: String, _ text: String) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(title).font(.ui(12)).foregroundStyle(Palette.muted)
            Text(figure).font(.figure(16, weight: .semibold)).foregroundStyle(Palette.text)
                .fixedSize(horizontal: false, vertical: true)
            if !text.isEmpty {
                Text(text).font(.ui(13)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
            }
        }
    }
}

struct PlanDecisions: View {
    let decisions: [PlanDecision]
    /// Settings, landed on the row of a knob.
    var openSetting: (String) -> Void
    /// A choice is changed where it is read, with the row Settings draws for it.
    var editable = false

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
            ForEach(list.indices, id: \.self) { DecisionRow(decision: list[$0], openSetting: openSetting, editable: editable) }
        }
    }
}

/// How this machine runs the model, as a walk through its parts (docs/screens.md, "Choices"): one
/// step per group the server places on the machine (`group_place`), each with the picture of the
/// part it is about (`group_part`), in a row of numbered steps that scrolls sideways. The open step
/// lists the plan's decisions in it first, each changed where it is read as before, then the group's
/// other settings, the deeper ones folded, with Back and Next naming the steps on either side. The
/// plan's notes close the walk. Every word is the server's or `ScreenWords`'. The web UI's
/// `DecisionWizard.svelte`.
private struct MachineWalkView: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var nav: Navigator
    let plan: PlanResult
    @State private var at = 0
    /// The key a link landed on: its decision opens and its field takes the focus.
    @State private var landed: String?
    @State private var failure: String?

    static let stepAnchor = "machine-step"

    private var steps: [MachineWalk.Step] {
        MachineWalk.steps(plan.decisions, params: engine.params, userKeys: engine.config?.userKeys ?? [])
    }

    var body: some View {
        let all = steps
        let notes = plan.decisions.filter { $0.group == "notes" }
        let others = MachineWalk.outside(plan.decisions, params: engine.params, steps: all)
        VStack(alignment: .leading, spacing: Grid.m) {
            if all.isEmpty && others.isEmpty {
                Text("The plan made no choice that is a setting.").font(.ui(15)).foregroundStyle(Palette.muted)
            } else if !all.isEmpty {
                let i = min(at, all.count - 1)
                path(all, open: i)
                step(all[i], index: i, all: all).id(Self.stepAnchor)
            }
            if !others.isEmpty {
                heading(ScreenWords.machineOthers)
                VStack(alignment: .leading, spacing: 0) {
                    ForEach(others, id: \.knob) { d in
                        DecisionRow(decision: d, openSetting: nav.openSetting, editable: true, startOpen: d.knob == landed)
                    }
                }
            }
            if !notes.isEmpty {
                Fold(title: "Notes", count: notes.count, hint: "What the plan measured and weighed. None of these is a setting.") {
                    VStack(alignment: .leading, spacing: 0) {
                        ForEach(notes.indices, id: \.self) { DecisionRow(decision: notes[$0], openSetting: nav.openSetting) }
                    }
                }
            }
        }
        .onAppear(perform: land)
        .onChange(of: nav.machineTarget) { _ in land() }
        .onChange(of: engine.params.count) { _ in land() }
    }

    /// A link to one row opens its step, once.
    private func land() {
        guard let key = nav.machineTarget, !engine.params.isEmpty else { return }
        nav.machineTarget = nil
        let all = steps
        if let i = MachineWalk.stepOf(all, key: key) {
            at = i
        } else if !MachineWalk.outside(plan.decisions, params: engine.params, steps: all).contains(where: { $0.knob == key }) {
            return
        }
        landed = key
    }

    private func go(_ i: Int) {
        withAnimation(.easeInOut(duration: 0.15)) { at = i }
        landed = nil
        failure = nil
    }

    // MARK: the row of steps

    private func path(_ all: [MachineWalk.Step], open: Int) -> some View {
        ScrollViewReader { row in
            ScrollView(.horizontal, showsIndicators: false) {
                HStack(spacing: Grid.s) {
                    ForEach(Array(all.enumerated()), id: \.element.id) { n, s in
                        chip(s, number: n + 1, on: n == open) { go(n) }.id(s.id)
                    }
                }
                .padding(.vertical, 2)
            }
            .onChange(of: open) { n in withAnimation { row.scrollTo(all[n].id, anchor: .center) } }
            .onAppear { row.scrollTo(all[open].id, anchor: .center) }
        }
        .accessibilityElement(children: .contain)
        .accessibilityLabel(ScreenWords.machinePath)
    }

    private func chip(_ s: MachineWalk.Step, number: Int, on: Bool, action: @escaping () -> Void) -> some View {
        let shape = RoundedRectangle(cornerRadius: 6)
        return Button(action: action) {
            HStack(spacing: Grid.s) {
                picture(s.part, size: CGSize(width: 40, height: 28))
                Text("\(number)").font(.figure(13)).foregroundStyle(Palette.muted)
                Text(s.label).font(.ui(14, weight: .semibold)).foregroundStyle(on ? Palette.text : Palette.muted)
                    .lineLimit(1)
                if s.yours > 0 {
                    Text(ScreenWords.stepYours(s.yours)).font(.ui(11)).foregroundStyle(Palette.accentInk).lineLimit(1)
                }
            }
            .padding(.vertical, 6)
            .padding(.leading, 6)
            .padding(.trailing, 10)
            .frame(minHeight: 44)
            .background(shape.fill(on ? Palette.surface2 : Palette.surface))
            .overlay(shape.stroke(on ? Palette.accent : Palette.line, lineWidth: 1))
            .contentShape(shape)
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(on ? .isSelected : [])
    }

    /// The part a step is about, as the mat draws it: the device that writes the answer, the memory,
    /// the storage; an icon for a step about no one part.
    @ViewBuilder
    private func picture(_ part: String, size: CGSize) -> some View {
        if let pic = MachineWalk.picture(plan, part: part) {
            Plate(picture: pic, size: size)
        } else {
            Image(systemName: "gearshape").font(.system(size: size.height * 0.6))
                .foregroundStyle(Palette.text).frame(width: size.width, height: size.height)
        }
    }

    // MARK: the open step

    private func step(_ s: MachineWalk.Step, index i: Int, all: [MachineWalk.Step]) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            HStack(alignment: .center, spacing: Grid.m) {
                picture(s.part, size: CGSize(width: 72, height: 48))
                VStack(alignment: .leading, spacing: 2) {
                    Text(ScreenWords.stepOf(i + 1, all.count)).font(.figure(12)).foregroundStyle(Palette.muted)
                    Text(s.label).font(.display(18)).foregroundStyle(Palette.text)
                    if !s.help.isEmpty {
                        Text(s.help).font(.ui(13)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
                    }
                }
            }
            if !s.decisions.isEmpty {
                heading(ScreenWords.stepDecided)
                VStack(alignment: .leading, spacing: 0) {
                    ForEach(s.decisions, id: \.knob) { d in
                        DecisionRow(decision: d, openSetting: nav.openSetting, editable: true, startOpen: d.knob == landed)
                    }
                }
            }
            if !s.rows.isEmpty {
                heading(ScreenWords.stepSettings)
                rows(s.rows, showLevel: false)
            }
            if !s.more.isEmpty {
                Fold(title: ScreenWords.stepMore(s.more.count), open: s.more.contains { $0.key == landed }, boxed: false) {
                    rows(s.more, showLevel: true)
                }
            }
            if let failure { Text(failure).font(.ui(12)).foregroundStyle(Palette.err) }
            HStack(spacing: Grid.s) {
                if i > 0 {
                    Button(ScreenWords.stepBack(all[i - 1].label)) { go(i - 1) }.buttonStyle(.appSecondary)
                }
                Spacer(minLength: 0)
                if i < all.count - 1 {
                    Button(ScreenWords.stepNext(all[i + 1].label)) { go(i + 1) }.buttonStyle(.appPrimary)
                }
            }
            .padding(.top, Grid.s)
        }
        .card(padding: 12)
    }

    private func heading(_ text: String) -> some View {
        Text(text).font(.ui(13, weight: .semibold)).foregroundStyle(Palette.muted).padding(.top, Grid.s)
    }

    /// The step's rows with the field Settings draws for each.
    private func rows(_ specs: [ParamSpec], showLevel: Bool) -> some View {
        let decisions = Dictionary((engine.config?.plan ?? []).map { ($0.knob, $0) }, uniquingKeysWith: { _, last in last })
        let reload = Set(engine.config?.reloadKeys ?? [])
        return VStack(alignment: .leading, spacing: 0) {
            ForEach(Array(specs.enumerated()), id: \.element.key) { n, spec in
                if n > 0 { Rectangle().fill(Palette.line).frame(height: 1) }
                ParamRow(spec: spec, showLevel: showLevel, decision: decisions[spec.key],
                         needsReload: reload.contains(spec.key), focusRequest: landed == spec.key, onError: { failure = $0 })
            }
        }
    }
}

/// One decision: its label, value and source; on a tap the one-line brief, the full reason behind
/// Why, and the way to the setting.
private struct DecisionRow: View {
    @EnvironmentObject private var engine: Engine
    let decision: PlanDecision
    var openSetting: (String) -> Void
    var editable = false
    @State private var open: Bool
    @State private var why = false
    @State private var failure: String?

    init(decision: PlanDecision, openSetting: @escaping (String) -> Void, editable: Bool = false, startOpen: Bool = false) {
        self.decision = decision
        self.openSetting = openSetting
        self.editable = editable
        _open = State(initialValue: startOpen)
    }

    /// The parameter table's editable row for this decision's knob, nil where there is none.
    private var spec: ParamSpec? {
        guard editable, decision.group != "notes" else { return nil }
        return engine.params.first { $0.key == decision.knob && $0.kind != .path && !$0.groupReadOnly }
    }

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
                    // The setting itself, here: a choice changed where it is read. A knob the table has
                    // no editable row for still opens Settings, its card and fold opened.
                    if let spec {
                        ParamRow(spec: spec, decision: d,
                                 needsReload: engine.config?.reloadKeys.contains(spec.key) == true,
                                 onError: { failure = $0 })
                        if let failure { Text(failure).font(.ui(12)).foregroundStyle(Palette.err) }
                    } else if !d.label.isEmpty, d.group != "notes" {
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
