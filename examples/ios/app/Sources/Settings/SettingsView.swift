import BmoeKit
import SwiftUI

/// Settings (docs/screens.md): the engine tunables a form offers, rendered from the parameter
/// table, and the few settings that are the app's own. "Set by you" first, every row holding a
/// value the person set, then one card per group of the table, in its order, listing the other
/// rows the table puts on a form; every card starts closed. Below them, a card that opens Machine,
/// where the rows about how this machine runs the model live (`group_place: machine`), and Advanced
/// settings: every other answer row a client may set, folded and cut into the same groups. A link (`Navigator.openSetting`)
/// opens its row's card and lands on it. Each row appears once.
struct SettingsView: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var nav: Navigator
    @EnvironmentObject private var preferences: Preferences
    /// The cards opened on this visit; everything else is closed, so the page opens as a short list.
    @State private var openCards: Set<String> = []
    @State private var appOpen = false
    @State private var shareOpen = false
    @State private var mineOpen = false
    @State private var advancedOpen = false
    @State private var focusKey: String?
    @State private var failure: String?
    @State private var confirmReset = false

    var body: some View {
        ScrollViewReader { proxy in
            Page {
                banners
                ShareSection(open: $shareOpen)
                AppearanceSection(open: $nav.appearanceOpen)
                // While the engine is down (a sharing change restarts it) the rows stay where they are, so
                // the page keeps its length and its scroll; a line above says why a change waits.
                if !engine.serverUp || engine.params.isEmpty {
                    Text(engine.serverUp ? Words.t("status.connecting") : Words.t("buddy.unreachable"))
                        .font(.ui(15)).foregroundStyle(Palette.muted)
                }
                if !engine.params.isEmpty {
                    Text(Words.t("settings.engine.lead")).font(.ui(13)).foregroundStyle(Palette.muted)
                        .fixedSize(horizontal: false, vertical: true)
                    tools
                    let mine = SettingsForm.setByYou(engine.params, config: engine.config)
                    if !mine.isEmpty { setByYouCard(mine) }
                    ForEach(SettingsForm.cards(engine.params, setByYou: Set(mine.map(\.key)))) { c in card(c) }
                    if engine.params.contains(where: \.onMachine) { machineCard }
                    let advanced = SettingsForm.advancedCards(engine.params, setByYou: Set(mine.map(\.key)))
                    if !advanced.isEmpty { advancedSection(advanced) }
                }
                AppSettingsSection(open: $appOpen)
                UpdatesSection()
                // Always here, on every front-end: a switch elsewhere hid it (#465).
                NavigationLink {
                    MetricsView()
                        .background(Palette.bg.ignoresSafeArea())
                        .navigationTitle(Words.t("settings.section.metrics"))
                        .navigationBarTitleDisplayMode(.inline)
                } label: {
                    HStack(spacing: Grid.s) {
                        Text(Words.t("settings.section.metrics")).font(.display(18)).foregroundStyle(Palette.accentInk)
                        Spacer()
                        Image(systemName: "chevron.right").foregroundStyle(Palette.muted)
                    }
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .card(padding: 12)
            }
            .onAppear { land(proxy) }
            .onChange(of: nav.settingTarget) { _ in land(proxy) }
            .onChange(of: engine.params.count) { _ in land(proxy) }
            .onChange(of: engine.config == nil) { _ in land(proxy) }
            .onDisappear { focusKey = nil }
        }
        .confirmationDialog(resetTitle, isPresented: $confirmReset, titleVisibility: .visible) {
            Button(Words.t("settings.reset"), role: .destructive) { resetAll() }
            Button(Words.t("action.keep"), role: .cancel) {}
        } message: {
            Text(Words.t("settings.mine.help"))
        }
    }

    private var resettable: [String] {
        engine.config.map { SettingsForm.resettable($0, params: engine.params) } ?? []
    }

    private var resetTitle: String {
        Words.tp("settings.reset.confirm", resettable.count)
    }

    @ViewBuilder
    private var banners: some View {
        if let c = engine.config {
            if !c.valid { Banner(text: Words.t("settings.invalid", ["error": c.error.isEmpty ? "" : ": \(c.error)"]), color: Palette.err) }
            if c.reloadRequired, engine.ready {
                Banner(text: Words.t("settings.reloadNeeded")) {
                    Button(Words.t("settings.reload")) { reload() }.buttonStyle(.appPrimary).disabled(!c.valid)
                }
            }
        }
        if let failure {
            Banner(text: failure, color: Palette.err) {
                Button(Words.t("action.dismiss")) { self.failure = nil }.buttonStyle(.appSecondary)
            }
        }
    }

    /// Reset all my values, when there is one.
    @ViewBuilder
    private var tools: some View {
        if !resettable.isEmpty {
            Button("\(Words.t("settings.reset.all")) (\(resettable.count))") { confirmReset = true }.buttonStyle(.appSecondary)
        }
    }

    // MARK: a card

    /// The way to Machine, where the rows about how this machine runs the model live, beside the plan
    /// that chooses them.
    private var machineCard: some View {
        Button { nav.open(.plan) } label: {
            VStack(alignment: .leading, spacing: Grid.s) {
                Text(Words.t("settings.onMachine")).font(.display(18)).foregroundStyle(Palette.text)
                Text(Words.t("settings.onMachine.help")).font(.ui(12)).foregroundStyle(Palette.muted)
                    .fixedSize(horizontal: false, vertical: true).multilineTextAlignment(.leading)
                HStack(spacing: 4) {
                    Text(Words.t("settings.onMachine.open")).font(.ui(15, bold: true)).foregroundStyle(Palette.accentInk)
                    Image(systemName: "chevron.right").font(.caption.bold()).foregroundStyle(Palette.accentInk)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .card(padding: 12)
    }

    /// Everything else about the answer a client may set, behind one fold and cut into the same
    /// groups: the experimental and debug rows among them.
    private func advancedSection(_ cards: [SettingsForm.Card]) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            CardHeader(title: "\(Words.t("settings.advanced")), \(cards.reduce(0) { $0 + $1.rows.count })",
                       detail: Words.t("settings.advanced.help"),
                       open: $advancedOpen)
            if advancedOpen { ForEach(cards) { c in card(c, key: Self.advancedKey(c.group), showLevel: true) } }
        }
        .card(padding: 12)
    }

    private static func advancedKey(_ group: String) -> String { " advanced:\(group)" }

    private func card(_ c: SettingsForm.Card, key: String? = nil, showLevel: Bool = false) -> some View {
        let id = key ?? c.group
        let open = openCards.contains(id)
        return VStack(alignment: .leading, spacing: Grid.s) {
            Button {
                if open { openCards.remove(id) } else { openCards.insert(id) }
            } label: {
                HStack(alignment: .firstTextBaseline, spacing: Grid.s) {
                    Text(c.label).font(.display(18)).foregroundStyle(Palette.accentInk)
                    Spacer()
                    Image(systemName: open ? "chevron.up" : "chevron.down").foregroundStyle(Palette.muted)
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            if !c.help.isEmpty {
                Text(c.help).font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
            }
            if open { rows(c.rows, readOnly: c.readOnly, showLevel: showLevel) }
        }
        .card(padding: 12)
    }

    /// Every value the person set, wherever its row sits in the table: one place to see and undo them.
    private func setByYouCard(_ specs: [ParamSpec]) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            CardHeader(title: "\(Words.t("settings.mine")), \(specs.count)", open: $mineOpen)
            if mineOpen { rows(specs, readOnly: false) }
        }
        .card(padding: 12)
    }

    private func rows(_ specs: [ParamSpec], readOnly: Bool, showLevel: Bool = false) -> some View {
        let decisions = Dictionary((engine.config?.plan ?? []).map { ($0.knob, $0) }, uniquingKeysWith: { _, last in last })
        let reload = Set(engine.config?.reloadKeys ?? [])
        return VStack(alignment: .leading, spacing: 0) {
            ForEach(Array(specs.enumerated()), id: \.element.key) { i, spec in
                if i > 0 { Rectangle().fill(Palette.line).frame(height: 1) }
                ParamRow(spec: spec, readOnly: readOnly, showLevel: showLevel, decision: decisions[spec.key],
                         needsReload: reload.contains(spec.key), focusRequest: focusKey == spec.key, onError: { failure = $0 })
                    .id("param-\(spec.key)")
            }
        }
    }

    // MARK: actions

    /// A link to one setting lands on it: "Set by you" opened when the person set it, else its group's
    /// card (under Advanced settings for a row the form leaves to the plan); the row scrolled into
    /// view and its field focused. Once per link.
    private func land(_ proxy: ScrollViewProxy) {
        guard let key = nav.settingTarget, engine.config != nil,
              let spec = engine.params.first(where: { $0.key == key }) else { return }
        nav.settingTarget = nil
        // A row about how this machine runs the model is on Machine, in its step.
        if spec.onMachine {
            nav.openMachineSetting(key)
            return
        }
        if SettingsForm.setByYou(engine.params, config: engine.config).contains(where: { $0.key == key }) {
            mineOpen = true
        } else if spec.form || spec.groupReadOnly {
            openCards.insert(spec.group)
        } else {
            advancedOpen = true
            openCards.insert(Self.advancedKey(spec.group))
        }
        focusKey = nil
        // After the cards above have opened, so the row is there to scroll to.
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) {
            withAnimation { proxy.scrollTo("param-\(key)", anchor: .center) }
            focusKey = key
            // The focus is taken once: a later visit opens on the page, not on this row.
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { if focusKey == key { focusKey = nil } }
        }
    }

    /// The model loaded again with the configuration as it now stands.
    private func reload() {
        Task {
            do { try await engine.load(engine.info?.model?.path) } catch { failure = error.localizedDescription }
        }
    }

    private func resetAll() {
        let keys = resettable
        Task {
            do { try await engine.setConfig(reset: keys) } catch { failure = error.localizedDescription }
        }
    }
}

/// One parameter: its label, its help, its control by type, what its value means and what is
/// usual, where its value came from and whether the loaded model runs with it.
struct ParamRow: View {
    @EnvironmentObject private var engine: Engine
    let spec: ParamSpec
    /// Shown, not edited: its group is set elsewhere (the model, from Models).
    var readOnly = false
    /// Say when the row is experimental or a debug aid (Advanced settings, where those rows live).
    var showLevel = false
    /// The applied plan's decision on this row, if it made one.
    var decision: PlanDecision?
    /// The value differs from the one the loaded session runs with (the server says which).
    var needsReload = false
    /// A link landed here: the field takes the focus.
    var focusRequest = false
    var onError: (String) -> Void

    @State private var text = ""
    @State private var more = false
    @FocusState private var focused: Bool
    /// A typed value waits for a pause, then saves (the web's form): the pending save, and whether
    /// one is under way, which the row says.
    @State private var pending: Task<Void, Never>?
    @State private var saving = false

    /// The typing pause a value saves after: the web form's.
    static let saveDelay: UInt64 = 400_000_000

    private var value: JSON { engine.config?[spec.key] ?? .null }
    private var userSet: Bool { engine.config?.userKeys.contains(spec.key) == true }
    private var source: SettingsForm.Source { SettingsForm.source(userSet: userSet, decision: decision) }
    private var rejected: String? { engine.config?.rejected[spec.key] }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .firstTextBaseline, spacing: Grid.s) {
                Text(spec.label).font(.ui(17)).foregroundStyle(Palette.text)
                Spacer(minLength: Grid.s)
                if spec.kind == .bool, !readOnly { toggle }
            }
            if readOnly {
                Text(readOnlyText).font(.ui(15)).foregroundStyle(Palette.text).lineLimit(2)
            } else if spec.kind != .bool {
                control
            }
            if let rejected {
                // The limits appear only here, beside a value the server refused.
                Text([rejected, spec.rangeText.map { "accepted: \($0)" }].compactMap { $0 }.joined(separator: ", "))
                    .font(.ui(12)).foregroundStyle(Palette.err)
            }
            help
            marks
        }
        .padding(.vertical, 10)
        .padding(.leading, SettingsForm.isDefault(spec, value) ? 0 : 6)
        .overlay(alignment: .leading) {
            // A value off its default is edged in the accent, as the web form does.
            if !SettingsForm.isDefault(spec, value) { Rectangle().fill(Palette.accent).frame(width: 2).padding(.vertical, 10) }
        }
        .onAppear {
            text = value.display
            if focusRequest { focused = true }
        }
        .onChange(of: value) { v in if !focused { text = v.display } }
        .onChange(of: focusRequest) { if $0 { focused = true } }
    }

    /// Beside one device choice: the plan's finding against it, in the server's words, and, for a card
    /// two backends drive, which of them, once the choice is the person's (`current`, the value in force).
    @ViewBuilder
    private func choiceExtras(_ c: ParamSpec.Choice, current: String?, onBackend: @escaping (String) -> Void) -> some View {
        if !c.verdict.isEmpty {
            Text(c.verdictWhy.isEmpty ? c.verdict : "\(c.verdict): \(c.verdictWhy)")
                .font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
        }
        if let current, c.backends.count > 1 {
            Picker(c.label, selection: Binding(get: { c.values.contains(current) ? current : c.value }, set: onBackend)) {
                ForEach(c.backends, id: \.value) { Text($0.label).tag($0.value) }
            }
            .pickerStyle(.segmented)
        }
    }

    /// The tag of "Automatic": no value of any row, since taking it sets none.
    private static let automatic = "\u{0}automatic"

    private var automaticText: String {
        let label = spec.automaticLabel.isEmpty ? "Automatic" : spec.automaticLabel
        let now = SettingsForm.automaticNow(spec, value, decision)
        return !userSet && !now.isEmpty ? "\(label) (now: \(now))" : label
    }

    private var readOnlyText: String {
        let shown = spec.kind == .path ? (value.display as NSString).lastPathComponent : value.display
        return shown.isEmpty ? "none" : shown
    }

    /// The help's first sentence, always; the rest and the named values on demand.
    @ViewBuilder
    private var help: some View {
        let parts = spec.helpParts
        let extra = [parts.rest.isEmpty ? nil : parts.rest,
                     spec.details.isEmpty ? nil : spec.details,
                     spec.special.isEmpty ? nil : spec.special.map { "\($0.value) = \($0.label)" }.joined(separator: "; ")]
            .compactMap { $0 }
        if !parts.lead.isEmpty {
            Text(parts.lead).font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
        }
        if !extra.isEmpty {
            if more {
                ForEach(extra, id: \.self) {
                    Text($0).font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
                }
            }
            Button(more ? Words.t("action.hideDetails") : Words.t("param.more")) { more.toggle() }
                .font(.ui(13)).foregroundStyle(Palette.accentInk).buttonStyle(.borderless)
        }
    }

    private var toggle: some View {
        Toggle("", isOn: Binding(get: { value.bool ?? false }, set: { set(.bool($0)) }))
            .labelsHidden()
            .tint(Palette.accent)
    }

    /// One option of a list of devices: a tick where several may hold together, a pick otherwise.
    private func pickRow(_ label: String, on: Bool, multi: Bool, _ change: @escaping (Bool) -> Void) -> some View {
        Button { change(multi ? !on : true) } label: {
            HStack(spacing: Grid.s) {
                Image(systemName: multi ? (on ? "checkmark.square.fill" : "square") : (on ? "largecircle.fill.circle" : "circle"))
                    .foregroundStyle(on ? Palette.accent : Palette.muted)
                Text(label).foregroundStyle(Palette.text)
                Spacer(minLength: 0)
            }
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(on ? .isSelected : [])
    }

    @ViewBuilder
    private var control: some View {
        switch spec.kind {
        case .choice where spec.automatic:
            // Every row of devices is one list, drawn the same way: Automatic first, then each option;
            // ticks where several may hold together, one pick otherwise. The processor alone is an
            // option of its own (emptyLabel), never what unticking every card leaves.
            let multi = spec.multiple
            let ticked = multi ? SettingsForm.multiSelected(spec, value) : []
            let chosen = !multi && userSet ? SettingsForm.choiceOf(spec, value.display) : nil
            VStack(alignment: .leading, spacing: Grid.s) {
                pickRow(automaticText, on: !userSet, multi: multi) { on in
                    if on { reset() } else if multi { set(.string(SettingsForm.multiValue(spec, ticked))) }
                }
                if multi, !spec.emptyLabel.isEmpty {
                    pickRow(spec.emptyLabel, on: value.display == spec.emptyValue, multi: true) { on in
                        if on { set(.string(spec.emptyValue)) }
                    }
                }
                if !multi, userSet, chosen == nil {
                    pickRow(value.display, on: true, multi: false) { _ in }
                }
                ForEach(spec.choices, id: \.value) { c in
                    let on = multi ? c.values.contains { ticked.contains($0) } : chosen?.value == c.value
                    pickRow(c.verdict.isEmpty ? c.label : "\(c.label) (\(c.verdict))", on: on, multi: multi) { tick in
                        if !multi {
                            if tick { set(.string(c.value)) }
                        } else {
                            let next = tick ? ticked + [c.value] : ticked.filter { !c.values.contains($0) && $0 != c.value }
                            set(.string(SettingsForm.multiValue(spec, next)))
                        }
                    }
                    choiceExtras(c, current: !(on && userSet) ? nil : multi ? c.values.first { ticked.contains($0) } : value.display) { to in
                        set(.string(multi ? SettingsForm.multiValue(spec, SettingsForm.withBackend(ticked, c, to)) : to))
                    }
                }
            }
            .font(.ui(15))
            .tint(Palette.accent)
        case .choice:
            Picker(spec.label, selection: Binding(get: { value.display }, set: { set(.string($0)) })) {
                ForEach(spec.choices, id: \.value) { Text($0.label).tag($0.value) }
            }
            .pickerStyle(.menu)
            .tint(Palette.accent)
        case .path:
            // A path a client may set: one of the files the server lists.
            Picker(spec.label, selection: Binding(get: { value.display }, set: { set(.string($0)) })) {
                Text(Words.t("param.none")).tag("")
                ForEach(engine.models.local) { Text($0.name).tag($0.path) }
            }
            .pickerStyle(.menu)
            .tint(Palette.accent)
        default:
            HStack(spacing: Grid.s) {
                TextField(spec.acceptsAuto ? "auto" : spec.label, text: $text)
                    .font(.ui(15))
                    .keyboardType(spec.kind == .text ? .default : spec.acceptsAuto ? .asciiCapable : .numbersAndPunctuation)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                    .focused($focused)
                    .onSubmit { commit() }
                    .onChange(of: focused) { f in if !f { commit() } }
                    .onChange(of: text) { _ in schedule() }
                    .padding(.horizontal, 10)
                    .padding(.vertical, 6)
                    .overlay(RoundedRectangle(cornerRadius: Grid.control, style: .continuous).strokeBorder(focused ? Palette.focus : Palette.lineStrong, lineWidth: Grid.line))
                if let unit = spec.unit { Text(unit).font(.ui(14)).foregroundStyle(Palette.muted) }
                if saving || pending != nil {
                    Text(Words.t("settings.saving")).font(.ui(12)).foregroundStyle(Palette.muted)
                }
                if spec.acceptsAuto && value.string != "auto" {
                    Button("auto") { set(.string("auto")) }.buttonStyle(.appSecondary)
                }
            }
            // Under the number: what the value means (0 = off), and what is usual. Never the type's limit.
            if spec.kind == .int || spec.kind == .float {
                HStack(spacing: Grid.s) {
                    if let named = spec.specialLabel(value) {
                        Text("= \(named)").font(.ui(12, weight: .semibold)).foregroundStyle(Palette.text)
                    }
                    if let usually = spec.typicalText { Text(usually).font(.ui(12)).foregroundStyle(Palette.muted) }
                }
            }
        }
    }

    /// One chip for where the value came from, the row's other marks, and the way back.
    private var marks: some View {
        let planText = decision.map { $0.valueText.isEmpty ? $0.value : $0.valueText } ?? ""
        return VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: Grid.s) {
                if !readOnly {
                    Badge(text: source.text, color: source == .you ? Palette.accent : source == .plan ? Palette.ok : Palette.muted)
                }
                if showLevel, spec.level == .experimental || spec.level == .debug {
                    Badge(text: spec.level.rawValue, color: Palette.warn)
                }
                if spec.lossy { Badge(text: Words.t("param.lossy"), color: Palette.warn) }
                if spec.scope == .request { Badge(text: Words.t("param.request"), color: Palette.accentInk) }
                if needsReload { Badge(text: Words.t("param.reload"), color: Palette.warn) }
            }
            if userSet, !readOnly {
                // Taking the plan's value is removing the person's: the plan's layer is beneath it.
                if SettingsForm.differsFromPlan(value, decision) {
                    link(planText.isEmpty ? Words.t("param.usePlan") : Words.t("param.usePlan.value", ["value": planText]))
                } else if decision?.isSet == true {
                    link(Words.t("param.letPlan"))
                } else {
                    link(Words.t("param.reset"))
                }
            }
        }
    }

    private func link(_ title: String) -> some View {
        Button(title) { reset() }.font(.ui(13)).foregroundStyle(Palette.accentInk).buttonStyle(.borderless)
    }

    /// A save once typing pauses, replacing the one a key before asked for.
    private func schedule() {
        pending?.cancel()
        guard focused, text != value.display else {
            pending = nil
            return
        }
        pending = Task {
            try? await Task.sleep(nanoseconds: Self.saveDelay)
            guard !Task.isCancelled else { return }
            pending = nil
            commit()
        }
    }

    /// Saves the typed value: a pause in typing, Return, or leaving the field. The server is the one
    /// to refuse it, and its reason shows under the row (the config's `rejected`): a text that is not
    /// a number goes as it is, so the refusal is the server's, in the server's words.
    private func commit() {
        pending?.cancel()
        pending = nil
        guard text != value.display else { return }
        set(spec.value(fromText: text) ?? .string(text))
    }

    private func set(_ v: JSON) {
        saving = true
        Task {
            defer { saving = false }
            do { try await engine.setConfig([spec.key: v]) } catch { onError("\(Words.t("settings.saveFailed")) \(error.localizedDescription)") }
        }
    }

    private func reset() {
        Task {
            do { try await engine.setConfig(reset: [spec.key]) } catch { onError(error.localizedDescription) }
        }
    }
}

/// A card's header: its title, a line under it, and the chevron that opens it.
private struct CardHeader: View {
    let title: String
    var detail = ""
    var detailColor = Palette.muted
    @Binding var open: Bool

    var body: some View {
        Button {
            open.toggle()
        } label: {
            VStack(alignment: .leading, spacing: 2) {
                HStack(alignment: .firstTextBaseline, spacing: Grid.s) {
                    Text(title).font(.display(18)).foregroundStyle(Palette.accentInk)
                    Spacer()
                    Image(systemName: open ? "chevron.up" : "chevron.down").foregroundStyle(Palette.muted)
                }
                if !detail.isEmpty {
                    Text(detail).font(.ui(13)).foregroundStyle(detailColor).lineLimit(2).multilineTextAlignment(.leading)
                }
            }
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
    }
}

/// The port the person prefers for the server, empty for the server's own default. Applied by
/// restarting the engine; the server moves past a port another program holds, and the field then says
/// where it went, so a client set up for the chosen port is pointed at the one in use.
struct PortField: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var preferences: Preferences
    @State private var text = ""
    @State private var error: String?
    @FocusState private var focused: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(Words.t("app.port")).font(.ui(13)).foregroundStyle(Palette.muted).padding(.top, 4)
            TextField("Default", text: $text)
                .font(.mono(15))
                .keyboardType(.numberPad)
                .focused($focused)
                .onSubmit(commit)
                .onChange(of: focused) { f in if !f { commit() } }
                .padding(.horizontal, 10)
                .padding(.vertical, 6)
                .overlay(RoundedRectangle(cornerRadius: Grid.control, style: .continuous)
                    .strokeBorder(error != nil ? Palette.warn : focused ? Palette.focus : Palette.line, lineWidth: Grid.line))
            if let hint = error ?? hint {
                Text(hint).font(.ui(12)).foregroundStyle(error != nil ? Palette.warn : Palette.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .onAppear { text = preferences.port > 0 ? String(preferences.port) : "" }
    }

    private var hint: String? {
        guard let listening = engine.port else { return nil }
        if preferences.port > 0, listening != preferences.port {
            return "Port \(preferences.port) is in use, so the engine is on \(listening)."
        }
        return "The engine listens on port \(listening). Changing it restarts the engine."
    }

    private func commit() {
        guard let p = ListenPort.chosen(text) else {
            error = "A port from \(ListenPort.min) to \(ListenPort.max), or empty for the default."
            return
        }
        error = nil
        guard p != preferences.port else { return }
        preferences.port = p
        engine.restart()
    }
}

/// Serving the engine to other devices (docs/screens.md): first in Settings, since it is what makes
/// the phone a server. Its header says the state while the card is closed: whether it serves, and
/// where. The key is the one kept in the keychain; the addresses are read when the card is drawn.
struct ShareSection: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var nav: Navigator
    @EnvironmentObject private var preferences: Preferences
    @Binding var open: Bool
    @State private var showKey = false
    @State private var copied: String?

    /// The addresses with the port the server took: none until it has taken one.
    private var urls: [String] {
        guard let port = engine.port else { return [] }
        return NetworkAddress.all().map { "http://\($0):\(port)" }
    }

    var body: some View {
        let on = preferences.shareOnNetwork
        let urls = on ? urls : []
        let starting = on && engine.port == nil && !NetworkAddress.all().isEmpty
        VStack(alignment: .leading, spacing: Grid.m) {
            CardHeader(title: Words.t("network.title"),
                       detail: !on ? Words.t("network.off") : starting ? Words.t("status.connecting")
                           : urls.first.map { Words.t("network.on", ["address": $0]) } ?? Words.t("network.noNetwork"),
                       detailColor: on && urls.isEmpty && !starting ? Palette.warn : Palette.muted,
                       open: $open)
            // Said while folded too: that this phone is a server other devices and apps may use is
            // the card's point, not a detail behind it.
            if !open {
                Text(Words.t("network.help"))
                    .font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
            }
            if open {
                Toggle(isOn: Binding(get: { preferences.shareOnNetwork }, set: {
                    preferences.shareOnNetwork = $0
                    engine.restart()
                })) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(Words.t("network.title")).foregroundStyle(Palette.text)
                        Text(Words.t("network.help"))
                            .font(.ui(12)).foregroundStyle(Palette.muted)
                    }
                }
                .tint(Palette.accent)
                if on { details(urls) }
            }
        }
        .card(padding: 12)
    }

    private func details(_ urls: [String]) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            Text("Address").font(.ui(13)).foregroundStyle(Palette.muted)
            if engine.port == nil {
                Text(Words.t("status.connecting"))
                    .font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
            } else if urls.isEmpty {
                Text(Words.t("network.noNetwork.help"))
                    .font(.ui(12)).foregroundStyle(Palette.warn).fixedSize(horizontal: false, vertical: true)
            }
            ForEach(urls, id: \.self) { url in
                HStack(spacing: Grid.s) {
                    Text(url).font(.mono(15)).foregroundStyle(Palette.text).textSelection(.enabled)
                    Spacer(minLength: Grid.s)
                    copyButton(url, id: url)
                }
            }
            Text("API key").font(.ui(13)).foregroundStyle(Palette.muted).padding(.top, 4)
            // Masked by default: the screen may be seen or recorded by someone the key is not for.
            // On its own full-width line, wrapping if it must, so no part of it is ever cut off.
            Text(keyBlocks(showKey ? engine.networkKey : String(repeating: "•", count: min(engine.networkKey.count, 24))))
                .font(.mono(15)).foregroundStyle(Palette.text).textSelection(.enabled)
                .fixedSize(horizontal: false, vertical: true)
            HStack(spacing: Grid.s) {
                Button(showKey ? Words.t("network.hide") : Words.t("network.show")) { showKey.toggle() }.buttonStyle(.appSecondary)
                copyButton(engine.networkKey, id: "key")
                Button(Words.t("network.newKey")) {
                    copied = nil
                    engine.newNetworkKey()
                }
                .buttonStyle(.appSecondary)
            }
            if let first = urls.first {
                Text(Words.t("network.client", ["url": "\(first)/v1"]))
                    .font(.ui(12)).foregroundStyle(Palette.muted).fixedSize(horizontal: false, vertical: true)
            }
            // Where the clients are switched on, what they need: said here whether or not the
            // status line's warning was dismissed.
            if engine.shared, engine.ready, let ctx = engine.contextAdvice, ctx.short {
                HStack(alignment: .center, spacing: Grid.s) {
                    Text(ctx.warning).font(.ui(12)).foregroundStyle(Palette.warn)
                        .fixedSize(horizontal: false, vertical: true)
                    Spacer(minLength: 0)
                    Button(Words.t("context.raise", ["label": ctx.label])) { nav.openSetting(ctx.key) }
                        .font(.ui(13, bold: true)).foregroundStyle(Palette.accentInk).buttonStyle(.borderless)
                }
            }
            PortField()
            Text(Words.t("network.unencrypted"))
                .font(.ui(12)).foregroundStyle(Palette.warn).fixedSize(horizontal: false, vertical: true)
        }
    }

    /// The key in blocks of four, to read it off the screen. Spaced by kerning rather than a
    /// character, so a selection copies the raw key, as Copy does.
    private func keyBlocks(_ key: String) -> AttributedString {
        var out = AttributedString()
        for (i, c) in key.enumerated() {
            var ch = AttributedString(String(c))
            if i % 4 == 3, i < key.count - 1 { ch.kern = 8 }
            out += ch
        }
        return out
    }

    private func copyButton(_ text: String, id: String) -> some View {
        Button(copied == id ? Words.t("network.copied") : Words.t("network.copy")) {
            UIPasteboard.general.string = text
            copied = id
        }
        .buttonStyle(.appSecondary)
    }
}

/// How the app looks: System or one palette, each shown in its own colours, applied at once.
struct AppearanceSection: View {
    @EnvironmentObject private var preferences: Preferences
    @Binding var open: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.m) {
            CardHeader(title: Words.t("settings.appearance"), open: $open)
            if open {
                VStack(alignment: .leading, spacing: 6) {
                    Text(Words.t("settings.theme")).foregroundStyle(Palette.text)
                    Text(Words.t("settings.theme.help", ["light": ThemeChoices.label(Palettes.systemLight),
                                                         "dark": ThemeChoices.label(Palettes.systemDark)]))
                        .font(.ui(13)).foregroundStyle(Palette.muted)
                    VStack(spacing: 0) {
                        ForEach(ThemeChoices.app.choices, id: \.self) { c in row(c) }
                    }
                    .overlay(RoundedRectangle(cornerRadius: Grid.small).strokeBorder(Palette.line, lineWidth: Grid.line))
                }
            }
        }
        .card(padding: 12)
    }

    private func row(_ choice: String) -> some View {
        let chosen = preferences.theme == choice
        return Button { preferences.theme = choice } label: {
            HStack(spacing: 12) {
                swatch(choice)
                Text(ThemeChoices.label(choice)).font(.ui(16)).foregroundStyle(Palette.text)
                Spacer()
                if chosen { Image(systemName: "checkmark").foregroundStyle(Palette.accentInk) }
            }
            .padding(.horizontal, 12).padding(.vertical, 10)
            .background(chosen ? Palette.accentTint : .clear)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(chosen ? .isSelected : [])
    }

    /// A palette's ground with its accent; System shows the two it moves between, split.
    private func swatch(_ choice: String) -> some View {
        let light = Palette.spec(choice, dark: false).tokens, dark = Palette.spec(choice, dark: true).tokens
        return ZStack {
            HStack(spacing: 0) {
                Rectangle().fill(Color(Palette.uiColor(light.bg)))
                Rectangle().fill(Color(Palette.uiColor(dark.bg)))
            }
            Rectangle().fill(Color(Palette.uiColor(dark.accent))).frame(width: 8, height: 8)
        }
        .frame(width: 28, height: 20)
        .overlay(Rectangle().strokeBorder(Palette.lineStrong, lineWidth: Grid.line))
        .accessibilityHidden(true)
    }
}

/// Updates, as on every front-end (docs/screens.md): nothing checks in the background; the button
/// asks the server to read the signed release feed. This app is built from source with Xcode, so a
/// newer release opens its page, which says what changed.
struct UpdatesSection: View {
    @EnvironmentObject private var engine: Engine
    @Environment(\.openURL) private var openURL
    @State private var info: UpdateInfo?
    @State private var checking = false
    @State private var error: String?

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.m) {
            Text(Words.t("updates.title")).font(.display(18)).foregroundStyle(Palette.accentInk)
            HStack(spacing: Grid.s) {
                VStack(alignment: .leading, spacing: 2) {
                    if let i = info {
                        Text(Words.t("updates.current", ["version": i.current])).foregroundStyle(Palette.text)
                        Text(i.available ? Words.t("updates.available", ["version": i.latest]) : Words.t("updates.latest"))
                            .font(.ui(12)).foregroundStyle(Palette.muted)
                    } else {
                        Text(Words.t("updates.check.help"))
                            .font(.ui(12)).foregroundStyle(Palette.muted)
                    }
                }
                Spacer()
                Button(checking ? Words.t("updates.checking") : Words.t("updates.check")) { check() }
                    .buttonStyle(.appSecondary)
                    .disabled(!engine.serverUp || checking)
            }
            if let i = info, i.available, let url = i.releasePage {
                Button("What is new in \(i.latest)") { openURL(url) }.buttonStyle(.appPrimary)
                Text("Pull the release and build the app again in Xcode.").font(.ui(12)).foregroundStyle(Palette.muted)
            }
            if let e = error {
                Text("\(Words.t("updates.failed")) \(e)")
                    .font(.ui(12)).foregroundStyle(Palette.warn)
            }
        }
        .card(padding: 12)
    }

    private func check() {
        checking = true
        error = nil
        Task {
            do { info = try await engine.api.update() } catch { self.error = error.localizedDescription }
            checking = false
        }
    }
}

/// The settings that are the app's own (docs/screens.md): starting and stopping the engine. Never
/// an engine parameter. A card that folds like the groups' cards.
struct AppSettingsSection: View {
    @EnvironmentObject private var engine: Engine
    @Binding var open: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.m) {
            CardHeader(title: "This app", detail: "How this phone runs the engine.", open: $open)
            if open {
                HStack(spacing: Grid.s) {
                    if engine.serverUp {
                        Button("Stop engine") { engine.stop() }.buttonStyle(.appDestructive)
                    } else {
                        Button("Start engine") { engine.start() }.buttonStyle(.appPrimary)
                    }
                    Spacer()
                    if let v = engine.info?.version { Text("engine \(v)").font(.ui(13)).foregroundStyle(Palette.muted) }
                }
            }
        }
        .card(padding: 12)
    }
}
