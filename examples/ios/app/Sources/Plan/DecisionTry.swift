import BmoeKit
import SwiftUI

/// One decision of the plan to change, the web's way (DecisionStep, TryValue, EffectList): Change
/// opens a value to try, the planner prices it on the facts it measured (`POST /api/plan/try`) a
/// moment after the value settles, and says what it would do: speed, memory, quality, what else
/// moves. Nothing is kept until Keep this; Back to automatic gives a value of the person's back.
struct DecisionTry: View {
    @EnvironmentObject private var engine: Engine
    let spec: ParamSpec
    let decision: PlanDecision
    @State private var open = false
    /// What Keep or Back to automatic did, said where it was done.
    @State private var said: String?
    @State private var draft = ""
    @State private var tried: PlanTry?
    @State private var busy = false
    @State private var error: String?

    /// The pause before the planner is asked: the answer follows the value, not every keystroke.
    static let askDelay: UInt64 = 350_000_000

    private var yours: Bool { engine.config?.userKeys.contains(spec.key) == true }

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            if !open {
                if let said {
                    Text(said + (engine.ready ? " " + Words.t("machine.nextLoad") : ""))
                        .font(.ui(13)).foregroundStyle(Palette.ok).fixedSize(horizontal: false, vertical: true)
                }
                Button(Words.t("machine.change")) {
                    said = nil
                    draft = decision.value
                    tried = nil
                    error = nil
                    open = true
                }
                .buttonStyle(.appSecondary)
            } else {
                if !spec.help.isEmpty { Text(spec.help).font(.ui(12)).foregroundStyle(Palette.muted) }
                TryValueField(spec: spec, value: $draft)
                if busy && tried == nil {
                    HStack(spacing: Grid.s) {
                        ProgressView().controlSize(.small)
                        Text(Words.t("machine.asking")).font(.ui(13)).foregroundStyle(Palette.muted)
                    }
                }
                if let error { Text(error).font(.ui(13)).foregroundStyle(Palette.err) }
                if let tried {
                    VStack(alignment: .leading, spacing: 6) {
                        (Text(Words.t("machine.wouldBe") + " ") + Text(tried.plan.sentence).bold())
                            .font(.ui(14)).foregroundStyle(Palette.text)
                        EffectList(effects: tried.effects)
                    }
                    .accessibilityElement(children: .combine)
                }
                WrapRow {
                    Button(Words.t("machine.keep")) { Task { await keep() } }
                        .buttonStyle(.appPrimary).disabled(busy || tried == nil || draft == decision.value)
                    if yours {
                        Button(Words.t("machine.backToAuto")) { Task { await backToAuto() } }
                            .buttonStyle(.appSecondary).disabled(busy)
                    }
                    Button(Words.t("machine.cancel")) { open = false }.buttonStyle(.appSecondary)
                }
                if spec.lossy { Text(Words.t("machine.lossy")).font(.ui(12)).foregroundStyle(Palette.warn) }
            }
        }
        // A value settles a moment after the last change, then the plan is asked.
        .task(id: open ? draft : nil) {
            guard open, !draft.isEmpty, draft != decision.value else { return }
            try? await Task.sleep(nanoseconds: Self.askDelay)
            guard !Task.isCancelled else { return }
            await ask()
        }
    }

    private var value: JSON { spec.value(fromText: draft) ?? .string(draft) }

    private func ask() async {
        busy = true
        error = nil
        defer { busy = false }
        do {
            tried = try await engine.api.tryPlan([spec.key: value])
        } catch {
            tried = nil
            self.error = error.localizedDescription
        }
    }

    private func keep() async {
        busy = true
        defer { busy = false }
        do {
            try await engine.setConfig([spec.key: value])
            open = false
            said = Words.t("machine.kept", ["label": spec.label])
        } catch {
            self.error = error.localizedDescription
        }
    }

    private func backToAuto() async {
        busy = true
        defer { busy = false }
        do {
            try await engine.setConfig(reset: [spec.key])
            open = false
            said = Words.t("machine.reset", ["label": spec.label])
        } catch {
            self.error = error.localizedDescription
        }
    }
}

/// A value to try for one parameter, drawn from its row in the table: on or off, one of its
/// choices, several of them, a number, or text. Nothing is saved here.
struct TryValueField: View {
    let spec: ParamSpec
    @Binding var value: String

    private var ticked: [String] { value.split(separator: ",").map(String.init) }

    var body: some View {
        if spec.kind == .bool {
            Picker(spec.label, selection: $value) {
                Text(Words.t("machine.on")).tag("true")
                Text(Words.t("machine.off")).tag("false")
            }
            .pickerStyle(.segmented)
        } else if !spec.choices.isEmpty && spec.multiple {
            VStack(alignment: .leading, spacing: 4) {
                ForEach(spec.choices, id: \.value) { c in
                    Toggle(c.label, isOn: Binding(get: { ticked.contains(c.value) }, set: { tick(c.value, $0) }))
                        .font(.ui(15)).tint(Palette.accent)
                }
            }
        } else if !spec.choices.isEmpty {
            Picker(spec.label, selection: $value) {
                ForEach(spec.choices, id: \.value) { Text($0.label).tag($0.value) }
            }
            .pickerStyle(.menu).tint(Palette.accent)
        } else {
            HStack(spacing: Grid.s) {
                TextField(spec.label, text: $value)
                    .font(.figure(15))
                    .keyboardType(spec.kind == .int || spec.kind == .float ? .numbersAndPunctuation : .default)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                    .padding(.horizontal, 10).padding(.vertical, 6)
                    .overlay(RoundedRectangle(cornerRadius: Grid.control, style: .continuous).strokeBorder(Palette.lineStrong, lineWidth: Grid.line))
                if let unit = spec.unit { Text(unit).font(.ui(14)).foregroundStyle(Palette.muted) }
                if spec.unit == "MiB", let mib = Double(value), mib >= 1024 {
                    Text("= \(ByteText.mib(mib))").font(.figure(13)).foregroundStyle(Palette.muted)
                }
            }
            if !spec.special.isEmpty {
                HStack(spacing: Grid.m) {
                    ForEach(spec.special, id: \.value) { s in
                        Button(s.label) { value = s.value }.font(.ui(13)).foregroundStyle(Palette.accentInk).buttonStyle(.borderless)
                    }
                }
            }
        }
    }

    private func tick(_ v: String, _ on: Bool) {
        let next = on ? ticked + [v] : ticked.filter { $0 != v }
        value = next.isEmpty ? spec.emptyValue : next.joined(separator: ",")
    }
}

/// What a tried change does, as the server worded it, each in its tone; a speed change with its two
/// rates as bars, and the settings the plan moved around it.
struct EffectList: View {
    let effects: [PlanTry.Effect]

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            ForEach(Array(effects.enumerated()), id: \.offset) { _, e in
                HStack(alignment: .firstTextBaseline, spacing: Grid.s) {
                    Image(systemName: e.tone == "ok" ? "checkmark.circle" : e.tone.isEmpty ? "info.circle" : "exclamationmark.triangle")
                        .foregroundStyle(Self.colour(e.tone))
                    VStack(alignment: .leading, spacing: 4) {
                        Text(e.text).font(.ui(14)).foregroundStyle(Palette.text).fixedSize(horizontal: false, vertical: true)
                        if e.code == "speed", let b = e.before, let a = e.after, max(a, b) > 0 {
                            Meter(fraction: b / max(a, b), color: Palette.muted, height: 4)
                            Meter(fraction: a / max(a, b), color: Self.colour(e.tone), height: 4)
                        }
                        ForEach(e.moved, id: \.knob) { m in
                            Text("\(m.label): \(m.before) → \(m.after)").font(.figure(12)).foregroundStyle(Palette.muted)
                        }
                    }
                }
            }
        }
    }

    static func colour(_ tone: String) -> Color {
        tone == "err" ? Palette.err : tone == "warn" ? Palette.warn : tone == "ok" ? Palette.ok : Palette.muted
    }
}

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
