import BmoeKit
import SwiftUI

/// Which screen is open, and the setting a link points at: the app's `#/settings/<key>`. The Plan
/// screen's decisions, the context warning and Apply's list link to a row of Settings this way.
@MainActor
final class Navigator: ObservableObject {
    enum Screen: String, CaseIterable, Identifiable {
        // In the bar's order. The plan is shown as the machine it runs on (docs/screens.md, "Wizard (the plan)").
        case chat, plan, models, settings
        var id: String { rawValue }

        /// The bar's word for it, the web sidebar's.
        var title: String {
            switch self {
            case .chat: return Words.t("nav.chat")
            case .plan: return Words.t("nav.plan")
            case .models: return Words.t("nav.models")
            case .settings: return Words.t("nav.settings")
            }
        }

        var icon: String {
            switch self {
            case .chat: return "bubble.left.and.bubble.right"
            case .models: return "shippingbox"
            case .plan: return "speedometer" // the gauge the web sidebar shows for the Wizard
            case .settings: return "slider.horizontal.3"
            }
        }
    }

    @Published var screen = Screen.chat
    /// The parameter Settings is to land on, once; nil when no link is pending.
    @Published var settingTarget: String?
    /// The parameter Machine's walk is to land on, once (a row about how this machine runs the
    /// model, `group_place: machine`); nil when no link is pending.
    @Published var machineTarget: String?
    /// The first run (docs/screens.md, "First run"): the catalog entry it is getting, from its
    /// Download until the conversation opens on it; and whether the person left it (Skip, or More
    /// models) for this launch.
    @Published var setupEntry: String?
    @Published var setupDismissed = false
    /// The first run is what the Models screen shows now: its bar says "Get started".
    @Published var setupShowing = false
    /// Settings' Appearance card is open: kept here, since choosing a palette redraws every screen.
    @Published var appearanceOpen = false
    /// Whether the first screen was chosen yet: a first visit with nothing on the device opens on
    /// Models instead of an empty Chat, and only the first.
    var startChosen = false

    func open(_ s: Screen) { screen = s }

    /// Machine, its walk opened on the step holding `key`.
    func openMachineSetting(_ key: String) {
        machineTarget = key
        screen = .plan
    }

    /// Settings, landed on the row of `key` (a key the server named). A row about how this machine
    /// runs the model lives on Machine: Settings sends a link to one there.
    func openSetting(_ key: String) {
        settingTarget = key
        screen = .settings
    }
}

/// The four screens in a bottom bar, the status line above every one of them. Metrics is not one:
/// it opens from Settings, where it always is.
struct RootView: View {
    typealias Screen = Navigator.Screen
    @EnvironmentObject private var nav: Navigator
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var preferences: Preferences

    init() {
        Self.styleBars()
    }

    var body: some View {
        TabView(selection: $nav.screen) {
            ForEach(Screen.allCases) { s in
                NavigationStack {
                    VStack(spacing: 0) {
                        StatusLine()
                        content(s)
                    }
                    .background(Palette.bg.ignoresSafeArea())
                    // The screens' own controls in the accent; the bar's, outside this, on the shell.
                    .tint(Palette.accent)
                    .toolbar {
                        ToolbarItem(placement: .principal) {
                            Text(s == .models && nav.setupShowing ? Words.t("nav.setup") : s.title)
                                .font(.display(19)).foregroundStyle(Palette.onShell)
                        }
                    }
                    .navigationBarTitleDisplayMode(.inline)
                    .shellBar()
                }
                .tint(Palette.onShell)
                .tabItem { Label(s.title, systemImage: s.icon) }
                .tag(s)
            }
        }
        .tint(Palette.accent)
        // Two palettes of one scheme resolve under the same traits, so nothing would tell UIKit or
        // SwiftUI to draw again: a new choice draws the screens anew instead.
        .id(preferences.theme)
        .preferredColorScheme(ThemeChoices.colorScheme(preferences.theme))
        .onAppear { applyTheme() }
        .onChange(of: preferences.theme) { _ in applyTheme() }
        // A measurement or a load that starts, from any screen or client, opens the Wizard, where
        // its progress and the plan it runs on are shown (as on every UI). The first run keeps its own
        // steps.
        .onChange(of: engine.starts) { _ in
            if !nav.setupShowing { nav.screen = .plan }
        }
        // A first visit with nothing on the device opens on Models: there is nothing to chat with.
        .onChange(of: engine.modelsListed) { listed in
            guard listed, !nav.startChosen else { return }
            nav.startChosen = true
            if engine.models.local.isEmpty, nav.screen == .chat { nav.screen = .models }
        }
    }

    @ViewBuilder
    private func content(_ s: Screen) -> some View {
        switch s {
        case .chat: ChatView(openModels: { nav.open(.models) })
        case .models: ModelsView()
        case .plan: PlanView()
        case .settings: SettingsView()
        }
    }

    /// The theme on the windows too: the bars are UIKit and resolve the palette's tokens from the
    /// window's style, and a scheme SwiftUI forced is not always handed back to the system by
    /// `preferredColorScheme(nil)` alone.
    private func applyTheme() {
        let style = ThemeChoices.interfaceStyle(preferences.theme)
        for case let scene as UIWindowScene in UIApplication.shared.connectedScenes {
            for window in scene.windows { window.overrideUserInterfaceStyle = style }
        }
    }

    /// The bars in the palette, titles in the display face and the tabs in the small capitals:
    /// UIKit's appearance, which SwiftUI's bars read. The top bar is the shell with its words in
    /// on-shell (every navigation bar, the sheets' too); the tab bar a sheet with a hairline over it.
    private static func styleBars() {
        let nav = UINavigationBarAppearance()
        nav.configureWithOpaqueBackground()
        nav.backgroundColor = UIColor(Palette.shell)
        nav.shadowColor = .clear
        nav.titleTextAttributes = [.foregroundColor: UIColor(Palette.onShell), .font: UIFont.face(.display, 19)]
        nav.largeTitleTextAttributes = [.foregroundColor: UIColor(Palette.onShell), .font: UIFont.face(.display, 32)]
        let plain = UIBarButtonItemAppearance()
        plain.normal.titleTextAttributes = [.foregroundColor: UIColor(Palette.onShell), .font: UIFont.face(.text, 17)]
        nav.buttonAppearance = plain
        nav.backButtonAppearance = plain
        let done = UIBarButtonItemAppearance()
        done.normal.titleTextAttributes = [.foregroundColor: UIColor(Palette.onShell), .font: UIFont.face(.text, 17, weight: .bold)]
        nav.doneButtonAppearance = done
        UINavigationBar.appearance().standardAppearance = nav
        UINavigationBar.appearance().scrollEdgeAppearance = nav
        UINavigationBar.appearance().compactAppearance = nav
        UINavigationBar.appearance().tintColor = UIColor(Palette.onShell)

        let tab = UITabBarAppearance()
        tab.configureWithOpaqueBackground()
        tab.backgroundColor = UIColor(Palette.surface)
        tab.shadowColor = UIColor(Palette.line)
        let item = UITabBarItemAppearance()
        let font = UIFont.face(.caps, 12)
        item.normal.titleTextAttributes = [.font: font, .foregroundColor: UIColor(Palette.muted)]
        item.normal.iconColor = UIColor(Palette.muted)
        item.selected.titleTextAttributes = [.font: font, .foregroundColor: UIColor(Palette.accentInk)]
        item.selected.iconColor = UIColor(Palette.accentInk)
        tab.stackedLayoutAppearance = item
        tab.inlineLayoutAppearance = item
        tab.compactInlineLayoutAppearance = item
        UITabBar.appearance().standardAppearance = tab
        UITabBar.appearance().scrollEdgeAppearance = tab
    }
}

extension View {
    /// A navigation bar on the shell: its background shown always, and the light status bar over it.
    func shellBar() -> some View { modifier(ShellBar()) }
}

/// The bar is told the screen's own scheme, which is the palette's (a dark palette's shell is dark,
/// a light one's light), so its status bar and controls read on it; the shell is fixed to that
/// scheme as well, so the bar never resolves another palette's shell.
private struct ShellBar: ViewModifier {
    @Environment(\.colorScheme) private var scheme

    func body(content: Content) -> some View {
        content
            .toolbarBackground(Palette.resolved(Palette.shell, scheme), for: .navigationBar)
            .toolbarBackground(.visible, for: .navigationBar)
            .toolbarColorScheme(scheme, for: .navigationBar)
    }
}

/// What the engine asks a person to know, over every screen (docs/screens.md, "The status line"):
/// an engine unreachable, connecting, planning, loading, failed or without a model, a download
/// under way, a context too small for the clients the server serves, and an answer the screen does
/// not show (a network client's, or the open conversation's while another screen is up), with Stop,
/// the only way to end it from there. A measurement or a load under way has Stop too
/// (`Engine.stopLoad`), and what Stop ended is said here, not as an error, until it is dismissed or
/// the next one starts. A load that did not open the model (it failed, or the engine stopped while
/// it ran: `ServerInfo.lastLoad`, kept by the server across restarts) is said with Dismiss until the
/// next load. A model ready is named with Unload, the model in use one tap away from any screen as the
/// web UI's model card has it; one writing an answer the composer shows, with its own Stop, says
/// nothing.
struct StatusLine: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var chat: ChatModel
    @EnvironmentObject private var nav: Navigator
    /// The load whose context warning was dismissed on this device; one at a time is enough.
    @AppStorage("ctxWarningDismissed") private var ctxDismissed = ""

    var body: some View {
        if needed { line }
    }

    /// The engine's own state calls for words, a download runs, or the context warning stands.
    private var needed: Bool { stateLine || ctxWarning != nil }

    /// The first row: the engine's words, an unseen answer's Stop, or a running download.
    private var stateLine: Bool {
        !engineFine || unseen || measuringOnly || stoppedWords != nil || lastLoad != nil || loadedIdle
            || Library.downloadSummary(engine.downloads) != nil
    }

    /// What came of the last load that did not open the model, while nothing is under way to say instead.
    private var lastLoad: LastLoad? {
        guard engine.serverUp, !engine.stoppable, let l = engine.info?.lastLoad else { return nil }
        return l
    }

    /// A model ready and quiet: named, with Unload.
    private var loadedIdle: Bool { engineFine && !engine.generating && !measuringOnly && engine.info?.model != nil }

    /// A measurement asked for on Machine, with a model loaded or not: it loads nothing after.
    private var measuringOnly: Bool { engine.measuring && engine.info?.state != .loading }

    /// What the last Stop ended, while nothing else is under way to say instead.
    private var stoppedWords: String? {
        guard let s = engine.stopped, !engine.stoppable, engine.info?.state != .error else { return nil }
        return StatusWords.stopped(s)
    }

    /// The words of the first row: a measurement or a Stop's outcome before the engine's own state.
    private func words(_ said: (text: String, mood: Mood)) -> String {
        if measuringOnly { return StatusWords.measuringPlan }
        if let stoppedWords { return stoppedWords }
        if let lastLoad { return lastLoad.text }
        if loadedIdle, let m = engine.info?.model { return Words.t("status.loadedModel", ["model": m.label]) }
        return engineFine ? Words.t("status.generating") : said.text
    }

    /// The engine writes an answer this screen does not show.
    private var unseen: Bool { engine.generating && !(nav.screen == .chat && chat.running) }

    /// Reachable with a model ready: the state a person needs no words for.
    private var engineFine: Bool { engine.serverUp && engine.info?.state == .ready }

    private var ctxWarning: ContextAdvice? {
        guard engine.ready, let ctx = engine.contextAdvice, ctx.warn, ctx.dismissKey != ctxDismissed else { return nil }
        return ctx
    }

    private var line: some View {
        let said = StatusWords.say(input)
        return VStack(alignment: .leading, spacing: Grid.s) {
            // A ready engine has no words to add: only the download or the warning brought the line.
            if stateLine {
                HStack(spacing: 10) {
                    if !engineFine || unseen || measuringOnly || stoppedWords != nil || lastLoad != nil || loadedIdle {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(words(said)).font(.ui(14, weight: .semibold))
                                .foregroundStyle((said.mood == .alert && stoppedWords == nil) || lastLoad != nil ? Palette.warn : Palette.muted)
                                .lineLimit(stoppedWords == nil && lastLoad == nil ? 1 : 3)
                            if let detail { Text(detail).font(.ui(12)).foregroundStyle(Palette.muted).lineLimit(2) }
                        }
                        .accessibilityElement(children: .combine)
                        .accessibilityAddTraits(.updatesFrequently)
                    }
                    Spacer(minLength: Grid.s)
                    downloads
                    action
                }
            }
            // A context below what a client of the server sends, while it serves the network: said
            // beside the model, with the way to the setting that raises it, until dismissed for
            // that model and context (docs/screens.md, "The status line").
            if let ctx = ctxWarning {
                HStack(alignment: .center, spacing: Grid.s) {
                    Text(ctx.warning).font(.ui(12)).foregroundStyle(Palette.warn).fixedSize(horizontal: false, vertical: true)
                    Spacer(minLength: 0)
                    Button(Words.t("context.raise", ["label": ctx.label])) { nav.openSetting(ctx.key) }
                        .font(.ui(13, bold: true)).foregroundStyle(Palette.accentInk).buttonStyle(.borderless)
                    Button { ctxDismissed = ctx.dismissKey } label: {
                        Image(systemName: "xmark").frame(minWidth: 44, minHeight: 44)
                    }
                    .foregroundStyle(Palette.muted).buttonStyle(.borderless)
                    .accessibilityLabel(Words.t("context.dismiss"))
                }
            }
        }
        .padding(.horizontal, Grid.m)
        .padding(.vertical, 8)
        .background(Palette.bg)
        .overlay(alignment: .bottom) { Rectangle().fill(Palette.line).frame(height: Grid.line) }
    }

    private var input: StatusWords.Input { .of(engine: engine) }

    /// Why the engine is not reachable, when the words alone leave a person stuck: the server runs
    /// inside this app, so a port another program holds is said here (README, "Run in the
    /// simulator"). A load's error is on Models, where "See Models" points.
    private var detail: String? {
        guard !engine.serverUp || engine.info == nil else { return nil }
        return engine.serverError.map { firstLine($0) }
    }

    /// A running download, on every screen: how many and the share done, leading back to Models.
    @ViewBuilder
    private var downloads: some View {
        if let d = Library.downloadSummary(engine.downloads) {
            Button { nav.open(.models) } label: { Badge(text: Library.downloadText(count: d.count, fraction: d.fraction), color: Palette.accent) }
                .buttonStyle(.plain)
        }
    }

    @ViewBuilder
    private var action: some View {
        if !engine.serverUp {
            Button(Words.t("engine.start")) { engine.start() }.buttonStyle(.appSecondary)
        } else if engine.stoppable {
            Button(engine.stopping ? Words.t("status.stopping") : Words.t("status.stop")) { Task { await engine.stopLoad() } }
                .buttonStyle(.appSecondary).disabled(engine.stopping)
        } else if stoppedWords != nil {
            Button(Words.t("action.dismiss")) { engine.dismissStopped() }.buttonStyle(.appSecondary)
        } else if lastLoad != nil {
            Button(Words.t("action.dismiss")) { Task { await engine.dismissLastLoad() } }.buttonStyle(.appSecondary)
        } else if unseen {
            Button(Words.t("status.stop")) { Task { await engine.cancel() } }.buttonStyle(.appSecondary)
        } else if loadedIdle {
            Button(Words.t("models.unload")) { Task { try? await engine.unload() } }.buttonStyle(.appSecondary)
        } else if let s = engine.info?.state, s == .empty || s == .error, nav.screen != .models {
            Button(Words.t("nav.models")) { nav.open(.models) }.buttonStyle(.appSecondary)
        }
    }

    private func firstLine(_ s: String) -> String { s.split(whereSeparator: \.isNewline).first.map(String.init) ?? s }
}

extension StatusWords.Input {
    /// The engine's state, as the words are chosen from it. The status line, while the engine is not
    /// ready, and the welcome read the same.
    @MainActor
    static func of(engine: Engine) -> StatusWords.Input {
        StatusWords.Input(reachable: engine.serverUp, engine: engine.serverUp ? engine.info?.state : nil)
    }
}
