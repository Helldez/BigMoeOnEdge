import BmoeKit
import SwiftUI

/// One setting, drawn the same way on Settings and the Wizard (the web UI's ParamField): its name,
/// a "?" that explains it (`ParamHelp`), and one control; set by the person, what it adds to the
/// command line. Words on the row are only what went wrong with its value. A switch
/// for on and off; a menu for the rest, Automatic first, then the values that fit this machine, then
/// one to type (or a file to pick); ticks for devices that may work together; a field for free text. A switch, a tick or a
/// menu saves at once, a typed value as `TypedField` says.
struct ParamRow: View {
    @EnvironmentObject private var engine: Engine
    let spec: ParamSpec
    /// Shown, not edited: its group is set elsewhere (the model, from Models).
    var readOnly = false
    /// Say when the row is experimental or a debug aid.
    var showLevel = false
    /// The plan's decision on this row, if it made one.
    var decision: PlanDecision?
    /// The value differs from the one the loaded session runs with (the server says which).
    var needsReload = false
    /// A link landed here: the row is outlined.
    var landing = false
    var onError: (String) -> Void

    /// "Custom" was taken: the field to type in is open.
    @State private var typing = false
    /// A file row: the system's picker is open, or the picked file is being copied.
    @State private var picking = false
    @State private var copying = false

    private var value: JSON { engine.config?[spec.key] ?? .null }
    private var userSet: Bool { engine.config?.userKeys.contains(spec.key) == true }
    private var flag: String { engine.config?.flags[spec.key] ?? "" }
    private var automatic: String { spec.automaticLabel.isEmpty ? Words.t("param.source.default") : spec.automaticLabel }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .center, spacing: Grid.s) {
                Text(spec.label).font(.ui(17)).foregroundStyle(Palette.text)
                if !readOnly { ParamHelp(spec: spec, flag: flag, why: userSet ? "" : decision?.brief ?? "") }
                Spacer(minLength: Grid.s)
                if !readOnly, spec.kind == .bool { toggle }
            }
            if readOnly { Text(readOnlyText).font(.ui(15)).foregroundStyle(Palette.text).lineLimit(2) }
            if !readOnly, spec.kind != .bool { control }
            if !readOnly, userSet, !flag.isEmpty {
                Text(flag).font(.system(size: 12, design: .monospaced)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
            }
            if let unmet = engine.config?.unmet[spec.key] { line(Text(unmet), colour: Palette.warn) }
            if let rejected = engine.config?.rejected[spec.key] {
                // The limits appear only here, beside a value the server refused.
                line(Text([rejected, spec.rangeText.map { "accepted: \($0)" }].compactMap { $0 }.joined(separator: ", ")), colour: Palette.err)
            }
            if !spec.multiple, let why = SettingsForm.choiceOf(spec, value)?.verdictWhy, !why.isEmpty { line(Text(why), colour: Palette.warn) }
            marks
        }
        .padding(.vertical, 10)
        .padding(.horizontal, landing ? 6 : 0)
        .overlay { if landing { RoundedRectangle(cornerRadius: Grid.control).strokeBorder(Palette.accent, lineWidth: 1) } }
    }

    private func line(_ text: Text, colour: Color = Palette.muted) -> some View {
        text.font(.ui(13)).foregroundStyle(colour).fixedSize(horizontal: false, vertical: true)
    }

    private var readOnlyText: String {
        let shown = spec.kind == .path ? (value.display as NSString).lastPathComponent : value.display
        return shown.isEmpty ? Words.t("param.none") : shown
    }

    private var toggle: some View {
        Toggle(spec.label, isOn: Binding(get: { value.bool ?? false }, set: { set(.bool($0)) }))
            .labelsHidden()
            .tint(Palette.accent)
    }

    // MARK: the menu

    /// One entry of the menu: no value of the person's, a value, or the field to type one in.
    private enum Entry: Hashable {
        case automatic, value(String), custom, file
    }

    private var automaticText: String {
        let now = userSet ? "" : SettingsForm.automaticNow(spec, value, decision)
        return now.isEmpty ? automatic : Words.t("param.automatic.now", ["label": automatic, "value": now])
    }

    /// The menu of a row that lists choices, with the field its Custom entry opens; the field alone
    /// for free text.
    @ViewBuilder
    private var control: some View {
        if spec.choices.isEmpty, !spec.file {
            TypedField(spec: spec, value: value, takeFocus: false, onSet: set, onDone: {})
        } else if spec.multiple {
            ticks
        } else {
            let chosen = userSet ? SettingsForm.choiceOf(spec, value) : nil
            let current: Entry = typing ? .custom : !userSet ? .automatic : .value(chosen?.value ?? value.display)
            Picker(spec.label, selection: Binding(get: { current }, set: take)) {
                Text(automaticText).tag(Entry.automatic)
                ForEach(spec.choices, id: \.value) { c in
                    Text(c.verdict.isEmpty ? c.label : "\(c.label) (\(c.verdict))").tag(Entry.value(c.value))
                }
                // A value of the person's that is not on the list stays in it while it is theirs.
                if userSet, chosen == nil { Text(SettingsForm.valueText(spec, value)).tag(Entry.value(value.display)) }
                if spec.file {
                    Text(Words.t("param.file")).tag(Entry.file)
                } else if spec.custom {
                    Text(Words.t("param.custom")).tag(Entry.custom)
                }
            }
            .pickerStyle(.menu)
            .labelsHidden()
            .tint(Palette.accent)
            .disabled(copying)
            .ggufImporter(isPresented: $picking, onPick: copy)
            if copying { ProgressView(Words.t("param.file.copying")).font(.ui(13)) }
            if typing { TypedField(spec: spec, value: value, takeFocus: true, onSet: set, onDone: { typing = false }) }
        }
    }

    /// Devices that may work together. Automatic ticked leaves them to the plan and shows what it holds;
    /// cleared, they are the person's, starting from what was in force.
    private var ticks: some View {
        let ticked = SettingsForm.tickedIn(spec, value)
        return VStack(alignment: .leading, spacing: 2) {
            tick(automaticText, on: !userSet) {
                if userSet { reset() } else { set(.string(ticked.isEmpty ? spec.emptyValue : ticked.joined(separator: ","))) }
            }
            ForEach(spec.choices, id: \.value) { c in
                let on = ticked.contains(c.value)
                tick(c.verdict.isEmpty ? c.label : "\(c.label) (\(c.verdict))", on: on) {
                    set(.string(SettingsForm.withTick(spec, ticked, c, !on)))
                }
                .disabled(!userSet)
                .opacity(userSet ? 1 : 0.6)
                if userSet, on, !c.verdictWhy.isEmpty { line(Text(c.verdictWhy), colour: Palette.warn) }
            }
            if userSet, ticked.isEmpty { line(Text(spec.emptyLabel)) }
        }
    }

    private func tick(_ label: String, on: Bool, _ flip: @escaping () -> Void) -> some View {
        Button(action: flip) {
            HStack(spacing: 10) {
                Image(systemName: on ? "checkmark.square.fill" : "square").foregroundStyle(on ? Palette.accent : Palette.muted)
                Text(label).font(.ui(15)).foregroundStyle(Palette.text).multilineTextAlignment(.leading)
                Spacer(minLength: 0)
            }
            .frame(minHeight: 44)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(on ? .isSelected : [])
    }

    private func take(_ e: Entry) {
        typing = e == .custom
        switch e {
        case .automatic: if userSet { reset() }
        case let .value(v): set(spec.value(fromText: v) ?? .string(v))
        case .custom: break
        case .file: picking = true
        }
    }

    /// The picked file, copied where the engine can open it, is the value.
    private func copy(_ url: URL) {
        copying = true
        Task {
            do { set(.string(try await engine.importModel(from: url).path)) } catch { onError(error.localizedDescription) }
            copying = false
        }
    }

    /// The row's marks, and the way back: on one line, or on two where they do not fit, never squeezed.
    /// "Set by you" is among them so a long name keeps its line.
    private var marks: some View {
        ViewThatFits(in: .horizontal) {
            HStack(spacing: Grid.s) {
                badges
                Spacer(minLength: 0)
                wayBack
            }
            VStack(alignment: .leading, spacing: Grid.s) {
                badges
                wayBack
            }
        }
    }

    private var badges: some View {
        HStack(spacing: Grid.s) {
            if userSet, !readOnly { Badge(text: Words.t("param.source.you"), color: Palette.accent) }
            if showLevel, spec.level == .experimental { Badge(text: Words.t("param.level.experimental"), color: Palette.warn) }
            if showLevel, spec.level == .debug { Badge(text: Words.t("param.level.debug"), color: Palette.warn) }
            if spec.lossy { Badge(text: Words.t("param.lossy"), color: Palette.warn) }
            if needsReload { Badge(text: Words.t("param.reload"), color: Palette.warn) }
        }
    }

    @ViewBuilder
    private var wayBack: some View {
        if userSet, !readOnly, !spec.multiple { // ticks have Automatic among them
            Button(Words.t("param.backTo", ["label": automatic.lowercased()])) { reset() }
                .font(.ui(13)).foregroundStyle(Palette.accentInk).buttonStyle(.borderless).lineLimit(1)
        }
    }

    private func set(_ v: JSON) {
        Task {
            do { try await engine.setConfig([spec.key: v]) } catch { onError("\(Words.t("settings.saveFailed")) \(error.localizedDescription)") }
        }
    }

    private func reset() {
        typing = false
        Task {
            do { try await engine.setConfig(reset: [spec.key]) } catch { onError(error.localizedDescription) }
        }
    }
}

/// A number (or `auto`, where the row accepts it) or free text. Saved by the check beside the field,
/// shown while the typed text differs from the saved value, by Return, or when the field is left.
/// Never on a pause: a pause saves a value still being typed ("0" on the way to "0.5").
private struct TypedField: View {
    let spec: ParamSpec
    let value: JSON
    /// The person just asked to type one.
    let takeFocus: Bool
    var onSet: (JSON) -> Void
    /// A value was saved, or left as it was.
    var onDone: () -> Void

    @State private var text = ""
    /// What was last sent: Return and the focus it takes away save a value once.
    @State private var sent = ""
    @State private var problem: String?
    @FocusState private var focused: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack(spacing: Grid.s) {
                TextField(spec.label, text: $text)
                    .font(.ui(15))
                    .keyboardType(spec.kind == .text ? .default : spec.acceptsAuto ? .asciiCapable : .numbersAndPunctuation)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                    .focused($focused)
                    .submitLabel(.done)
                    .onSubmit { commit() }
                    // Left with nothing typed: the field stays, so a focus that moves while the menu
                    // closes does not take it away.
                    .onChange(of: focused) { f in if !f, text != sent { commit() } }
                    .onChange(of: text) { _ in problem = nil }
                    .padding(.horizontal, 10)
                    .padding(.vertical, 6)
                    .overlay(RoundedRectangle(cornerRadius: Grid.control, style: .continuous)
                        .strokeBorder(problem != nil ? Palette.err : focused ? Palette.focus : Palette.lineStrong, lineWidth: Grid.line))
                if let unit = spec.unit { Text(unit).font(.ui(14)).foregroundStyle(Palette.muted) }
                // Tapping beside the field or leaving the screen keeps the focus, so Return and the
                // focus alone could lose a typed value: the check saves it in one tap.
                if text != sent {
                    Button { commit() } label: { Image(systemName: "checkmark") }
                        .buttonStyle(.appSecondary)
                        .accessibilityLabel(Words.t("param.save"))
                }
            }
            if let problem { Text(problem).font(.ui(12)).foregroundStyle(Palette.err) }
        }
        .onAppear {
            text = value.display
            sent = text
            if takeFocus { focused = true }
        }
        .onChange(of: value) { v in
            sent = v.display
            if !focused { text = sent }
        }
    }

    private func commit() {
        if text != sent {
            problem = SettingsForm.problem(spec, text)
            guard problem == nil, let v = spec.value(fromText: text) else { return }
            sent = text
            onSet(v)
        }
        onDone()
    }
}
