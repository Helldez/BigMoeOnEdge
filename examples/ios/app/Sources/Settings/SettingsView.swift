import BmoeKit
import SwiftUI

/// Settings (docs/screens.md): the engine tunables a form offers, rendered from the parameter
/// table, and the few settings that are the app's own. One card per group of the table, in its order,
/// listing the rows the table puts on a form; every card starts closed and says how many of its rows
/// the person set. Above them, Set by you: every value of the person's in one list. Below them, a card
/// that opens the Wizard, which walks through the rows about how this machine runs the model
/// (`group_place: machine`), and Advanced settings: every other row a client may set, those among them,
/// folded and cut into the same groups. A link (`Navigator.openSetting`) opens its row's card and lands
/// on it.
struct SettingsView: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var nav: Navigator
    @EnvironmentObject private var preferences: Preferences
    /// The cards opened on this visit; everything else is closed, so the page opens as a short list.
    @State private var openCards: Set<String> = []
    @State private var appOpen = false
    @State private var shareOpen = false
    @State private var advancedOpen = false
    @State private var yoursOpen = false
    /// What Set by you lists, taken as it opens: a row set or reset while it is open stays where it is,
    /// so nothing moves under the finger, and one just reset can be set again.
    @State private var yoursListed: [String] = []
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
                    yoursSection
                    ForEach(SettingsForm.cards(engine.params)) { c in card(c) }
                    if engine.params.contains(where: \.onMachine) { machineCard }
                    let advanced = SettingsForm.advancedCards(engine.params)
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

    /// Every value the person set, wherever its row is, and the way to take them all back.
    @ViewBuilder
    private var yoursSection: some View {
        let mine = SettingsForm.yours(engine.params, userKeys: engine.config?.userKeys ?? [])
        let listed = yoursOpen ? engine.params.filter { yoursListed.contains($0.key) } : mine
        if !listed.isEmpty {
            VStack(alignment: .leading, spacing: Grid.s) {
                CardHeader(title: "\(Words.t("settings.yours")), \(listed.count)", detail: Words.t("settings.yours.help"),
                           open: Binding(get: { yoursOpen }, set: {
                               yoursListed = mine.map(\.key)
                               yoursOpen = $0
                           }))
                if yoursOpen {
                    rows(listed, readOnly: false, showLevel: true, place: "yours-")
                    if !resettable.isEmpty {
                        Button("\(Words.t("settings.reset.all")) (\(resettable.count))") { confirmReset = true }.buttonStyle(.appSecondary)
                    }
                }
            }
            .card(padding: 12)
        }
    }

    // MARK: a card

    /// The way to the Wizard, which walks through how this machine runs the model beside the plan that
    /// chooses it.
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

    /// Everything else a client may set, behind one fold and cut into the same groups.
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
                    let yours = SettingsForm.yours(c.rows, userKeys: engine.config?.userKeys ?? []).count
                    if yours > 0 {
                        Text(Words.t("machine.step.yours", ["n": yours])).font(.ui(12)).foregroundStyle(Palette.accentInk)
                    }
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

    /// `place`: which list of the page this is, where a row is on it twice. A link lands on the row in
    /// its own card.
    private func rows(_ specs: [ParamSpec], readOnly: Bool, showLevel: Bool = false, place: String = "") -> some View {
        let decisions = Dictionary((engine.config?.plan ?? []).map { ($0.knob, $0) }, uniquingKeysWith: { _, last in last })
        let reload = Set(engine.config?.reloadKeys ?? [])
        return VStack(alignment: .leading, spacing: 0) {
            ForEach(Array(specs.enumerated()), id: \.element.key) { i, spec in
                if i > 0 { Rectangle().fill(Palette.line).frame(height: 1) }
                ParamRow(spec: spec, readOnly: readOnly, showLevel: showLevel, decision: decisions[spec.key],
                         needsReload: reload.contains(spec.key), landing: place.isEmpty && focusKey == spec.key, onError: { failure = $0 })
                    .id("param-\(place)\(spec.key)")
            }
        }
    }

    // MARK: actions

    /// A link to one setting lands on it: its group's card opened (under Advanced settings for a row the form leaves to the plan); the row scrolled into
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
        if spec.form || spec.groupReadOnly {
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
            DispatchQueue.main.asyncAfter(deadline: .now() + 2) { if focusKey == key { focusKey = nil } }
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
