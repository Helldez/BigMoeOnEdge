import BmoeKit
import Foundation

/// The one engine, as the screens see it: what the server's event stream says, and the calls the
/// screens make. The server runs inside this app; this object starts it, connects to it on
/// loopback with the key it was started with, checks the server it reaches is that one, and keeps
/// reconnecting, so a screen never has to know whether the server is up, only what the state says.
///
/// Nothing here knows an engine parameter by name: the settings screen renders whatever
/// `GET /api/params` describes, and the plan screen whatever the planner decided.
@MainActor
final class Engine: ObservableObject {
    /// The server answers, and is the one this app started.
    @Published private(set) var serverUp = false
    /// Why it is not up: not started yet, stopped, ended, or a port someone else holds.
    @Published private(set) var serverError: String?
    /// Whether the running server listens on the network, with the shown key.
    @Published private(set) var shared = false
    /// The port the running server took (ListenPort), once it has: nil while it starts.
    @Published private(set) var port: Int?
    @Published private(set) var info: ServerInfo?
    @Published private(set) var params: [ParamSpec] = []
    @Published private(set) var config: ConfigState?
    @Published private(set) var models = ModelsList.empty
    /// The server has listed the models once: until then an empty list says nothing.
    @Published private(set) var modelsListed = false
    @Published private(set) var downloads: [String: DownloadProgress] = [:]
    /// Per catalog entry, what a stopped download of it already has on the device: the row offers
    /// Resume with it, and Delete partial download.
    @Published private(set) var partials: [String: Int64] = [:]
    @Published private(set) var live = Telemetry()
    @Published private(set) var lastDone: JSON?
    /// The stage a measurement is in (Measure, or an auto load), from `plan_progress`; nil when none runs.
    @Published private(set) var planProgress: PlanProgress?
    /// The load under way: the seconds the server reported and when; a screen counts on from them.
    @Published private(set) var loadBase: (elapsed: Double, at: Date)?
    /// The plan the server holds for the chosen model (`GET /api/plan?cached=1`, never a measurement):
    /// read when the server is reached, when a session opens and when a turn ends, so the Plan screen
    /// opens on it at once and its measured figures land when the answer does, whichever screen is open.
    @Published private(set) var plan: PlanResult?
    @Published private(set) var planError: String?
    /// A measurement asked for (`?measure=1`) is in flight: the person's tap, never automatic.
    @Published private(set) var measuring = false
    /// How many measurements and loads were seen starting, by this app or any other client: the app
    /// opens the Wizard on each, where its progress and its plan are shown (as every UI does).
    @Published private(set) var starts = 0
    /// Stop was asked for the measurement or load under way; cleared once the engine has settled.
    @Published private(set) var stopping = false
    /// What the last Stop ended, said like a failed load but not as an error, until the next starts.
    @Published private(set) var stopped: StatusWords.Stopped?
    /// What Stop was asked of, until the engine says how it ended.
    private var stopAsked: StatusWords.Stopped?
    /// Answers finished since launch: each is a timed run that sets the model list's speeds right.
    @Published private(set) var turnsDone = 0
    /// `log` events since launch: the engine log on Metrics reads its lines again (`GET /api/log`).
    @Published private(set) var logEvents = 0
    /// `discover` events since launch: the server's found models changed.
    @Published private(set) var discoveries = 0

    let paths = AppPaths.current
    let preferences = Preferences()
    private let server = EngineServer()
    private let downloader: ModelDownloader
    /// The client of the server this launch started, made once that server has said which port it
    /// took: until then there is none, so the key is never sent to a port the app only assumed.
    private var client: APIClient?
    /// Throws as a closed port would while no server of this app listens.
    var api: APIClient {
        get throws {
            guard let c = client else { throw URLError(.cannotConnectToHost) }
            return c
        }
    }
    /// Each start is a launch of its own: what an earlier one finds out arrives too late to count.
    private var launch = 0
    private var connector: Task<Void, Never>?
    private var restartAfterExit = false
    /// The conversations' events (`conversation`, `item`, `delta`, and `done` for the figures of the
    /// turn that ended): the chat's model reads them off
    /// the one event stream rather than holding a second one.
    var conversationEvents: ((String, JSON) -> Void)?
    /// The server was reached (again): what the chat keeps of the server is read anew.
    var connected: (() -> Void)?

    init() {
        downloader = ModelDownloader(modelsDir: paths.documents, resumeDir: paths.downloads)
        downloader.onChange = { [weak self] progress in
            Task { @MainActor in self?.downloads = progress }
        }
        downloader.onLanded = { [weak self] in
            Task { @MainActor in await self?.refreshModels() }
        }
        downloader.reattach()
    }

    var ready: Bool { serverUp && info?.ready == true }
    var generating: Bool { info?.generating == true }
    var loading: Bool { info?.busyLoading == true }
    /// Something Stop can end runs: a measurement (with or without a model) or a load.
    var stoppable: Bool { measuring || loading }

    /// The loaded session's context against what a client of the server sends, worded with the
    /// parameter table's label for the setting that raises it.
    var contextAdvice: ContextAdvice? { ContextAdvice(model: info?.model, params: params) }

    /// The catalog entries whose transfers run.
    var downloading: Set<String> { Set(downloads.filter { $0.value.state == .running }.keys) }

    /// The key the server is shared on the network with: made once, kept in the keychain.
    var networkKey: String {
        if let k = Keychain.read(Preferences.networkKeyAccount), !k.isEmpty { return k }
        let k = APIClient.randomKey()
        Keychain.write(Preferences.networkKeyAccount, k)
        return k
    }

    /// Replaces the network key with a fresh one, made as the first was, and restarts the server so
    /// it serves with it: a client holding the old key is refused from then on.
    func newNetworkKey() {
        Keychain.write(Preferences.networkKeyAccount, APIClient.randomKey())
        // The key is read from the keychain, not published: the screens showing it redraw now.
        objectWillChange.send()
        restart()
    }

    // MARK: the server's life

    /// Starts the server if it is not running, and keeps the state following it.
    func start() {
        guard !server.running else { return }
        let share = preferences.shareOnNetwork
        // A fresh key per launch on loopback; the shown one when the network is served.
        let key = share ? networkKey : APIClient.randomKey()
        launch += 1
        let mine = launch
        client = nil
        port = nil
        shared = share
        serverError = nil
        server.start(.init(share: share, key: key, port: preferences.port), paths: paths) { [weak self] code in
            self?.serverExited(code)
        }
        Task { await followPort(launch: mine, key: key) }
        if connector == nil { connector = Task { await connectForever() } }
    }

    /// The port, once the server of `launch` has bound it: before its slow start-up (the compute
    /// backends), so the app connects and waits in the listen queue rather than guess. Given up when
    /// that server stops first; its exit then says why.
    private func followPort(launch mine: Int, key: String) async {
        let file = EngineServer.portFile(paths)
        while server.running, launch == mine {
            if let p = ListenPort.read(file) {
                client = APIClient(baseURL: EngineServer.baseURL(port: p), apiKey: key)
                port = p
                return
            }
            try? await Task.sleep(nanoseconds: 50_000_000)
        }
    }

    /// Stops the server (and frees the model). `start()` brings it back.
    func stop() {
        restartAfterExit = false
        if !server.stop() { serverError = Words.t("buddy.unreachable") }
    }

    /// A changed sharing setting: the server stops and starts again on the other address.
    func restart() {
        guard server.running else { return start() }
        restartAfterExit = true
        server.stop()
    }

    private func serverExited(_ code: Int32) {
        serverUp = false
        info = nil
        client = nil
        port = nil
        if restartAfterExit {
            restartAfterExit = false
            start()
            return
        }
        // Exit 1 at start is every port in reach held by other programs (the server says so on its log).
        serverError = code == 0 ? Words.t("engine.stopped") : Words.t("engine.exited", ["code": code])
    }

    // MARK: the event stream

    private func connectForever() async {
        var backoff: UInt64 = 500_000_000
        while !Task.isCancelled {
            // Nothing to reach until the server this launch started has said where it listens.
            guard server.running, let a = client else {
                try? await Task.sleep(nanoseconds: server.running ? 100_000_000 : 500_000_000)
                continue
            }
            do {
                guard try await a.isOurs() else {
                    // Something answers on the port and it is not the server this launch started. The
                    // server holds its port alone and wrote it once bound, so this is not expected; a
                    // conversation is still not handed to it.
                    serverError = Words.t("engine.portTaken", ["port": port.map(String.init) ?? "?"])
                    try? await Task.sleep(nanoseconds: 5_000_000_000)
                    continue
                }
                for try await event in a.events() {
                    guard a === client else { break }
                    if !serverUp {
                        serverUp = true
                        serverError = nil
                        backoff = 500_000_000
                        Task { await refreshStatic() }
                        connected?()
                    }
                    handle(event)
                }
            } catch {
                // A closed port while the server starts or after it ended is not news; anything
                // else is what a person needs to read.
                if server.running, !(error is URLError) { serverError = "\(Words.t("status.unreachable")): \(error.localizedDescription)" }
            }
            serverUp = false
            try? await Task.sleep(nanoseconds: backoff)
            backoff = min(backoff * 2, 5_000_000_000)
        }
    }

    /// What does not travel on the stream: the parameter table, the config and the models.
    private func refreshStatic() async {
        await refreshParams()
        if let c = try? await api.config() { config = c }
        await refreshModels()
        await refreshPlan()
    }

    /// The parameter table. Its rows that name a file list the ones found for the model in use, so it is
    /// read again when the model or the files on the phone change.
    private func refreshParams() async {
        if let p = try? await api.params(), p != params { params = p }
    }

    /// The plan held, without measuring; skipped while a measurement runs, which answers instead.
    func refreshPlan() async {
        guard !measuring else { return }
        do {
            plan = try await api.plan(measure: false)
            planError = nil
        } catch {
            planError = error.localizedDescription
        }
    }

    /// Measure the device for the chosen model: the probes run, and the plan shown is the new one.
    func measurePlan() async {
        guard !measuring else { return }
        measuring = true
        starts += 1
        planError = nil
        stopped = nil
        var cancelled = false
        do {
            let p = try await api.plan(measure: true)
            // A stopped measurement kept nothing: the plan shown stays the one held before it.
            cancelled = p.available && p.cancelled
            if !cancelled { plan = p }
        } catch {
            planError = error.localizedDescription
        }
        measuring = false
        planProgress = nil
        settleStop(cancelled)
    }

    /// Stop the measurement or the load under way (`POST /api/cancel`, which reaches both): the engine
    /// ends it at its next boundary and goes back to where it was, and the screens say it was stopped.
    func stopLoad() async {
        guard !stopping, stoppable else { return }
        stopAsked = measuring && info?.state != .loading ? .measure : .load
        stopping = true
        do {
            try await api.cancel()
        } catch {
            // Not reached: the next state says whether anything stopped, and Stop can be pressed again.
            stopAsked = nil
            stopping = false
        }
    }

    func dismissStopped() { stopped = nil }

    /// The work Stop was asked of has ended: said as stopped only where it ended without its result.
    private func settleStop(_ byStop: Bool) {
        guard let asked = stopAsked else { return }
        if byStop { stopped = asked }
        stopAsked = nil
        stopping = false
    }

    func refreshModels() async {
        if let m = try? await api.models() {
            models = m
            modelsListed = true
        }
        if !params.isEmpty { await refreshParams() }
        // The app downloads for itself here, so what a stopped transfer kept is its own to report.
        var p: [String: Int64] = [:]
        for e in models.catalog { if let got = downloader.partial(e) { p[e.id] = got } }
        partials = p
    }

    private func handle(_ e: SSEEvent) {
        guard let o = try? JSON(parsing: e.data) else { return }
        switch e.event {
        case "state":
            let next = ServerInfo(o)
            let before = info
            info = next
            // A load or measurement that begins clears what the last Stop said; one that ends after a
            // Stop ended by it where the engine is empty again (a load that won the race opens as
            // usual). A measurement this app asked for settles when its answer comes (measurePlan).
            if next.busyLoading, before?.busyLoading != true {
                stopped = nil
                starts += 1
            } else if !next.busyLoading, !measuring {
                settleStop(next.state == .empty)
            }
            if next.busyLoading {
                // The server's count where it gives one; an older server's load counts from its first event.
                if let s = next.loadElapsedSeconds { loadBase = (s, Date()) } else if loadBase == nil { loadBase = (0, Date()) }
            } else {
                loadBase = nil
            }
            if next.ready, before?.model?.path != next.model?.path || before?.model?.loadSeconds != next.model?.loadSeconds {
                // A new session: the models list may have changed.
                Task { await refreshModels() }
                // A new session runs a plan of its own (an auto load's, or the settings as they were).
                Task { await refreshPlan() }
            }
        case "config":
            let before = SettingsForm.loadTarget(params, config: config)
            config = ConfigState(o)
            if !params.isEmpty, SettingsForm.loadTarget(params, config: config) != before { Task { await refreshParams() } }
        case "token":
            var t = live
            t.apply(token: o)
            // The threads the figures are read against belong to the session that produced them.
            if let m = info?.model {
                t.computeThreads = m.computeThreads
                t.busyThreads = m.busyThreads
            }
            if t.step <= 1 { t.avgTokensPerSecond = -1 }
            live = t
        case "done":
            var t = live
            t.apply(done: o)
            live = t
            lastDone = o
            // The turn's figures belong to the answer it wrote: the chat puts them under it.
            conversationEvents?("done", o)
            // A finished turn is a new measurement beside the plan the model runs with.
            if info?.model != nil { Task { await refreshPlan() } }
            turnsDone += 1
        case "discover":
            discoveries += 1
        case "plan_progress":
            // A measurement with a model loaded leaves the state ready: its first stage is its start.
            let next = PlanProgress(o)
            if next != nil, planProgress == nil { starts += 1 }
            planProgress = next
        case "log":
            logEvents += 1
        case "conversation", "item", "delta", "prefill":
            conversationEvents?(e.event, o)
        default:
            break // downloads are the app's own here, not the server's
        }
    }

    /// The live card starts from zero at each generation.
    func resetLive() {
        live = Telemetry()
        lastDone = nil
    }

    // MARK: calls

    /// A load the person stopped is no failure: the status line says it was stopped.
    func load(_ path: String?) async throws {
        do {
            try await api.load(model: path)
        } catch let e as APIError where e.code == APIError.stopped {
            return
        }
    }
    func unload() async throws { try await api.unload() }
    func cancel() async { try? await api.cancel() }

    /// A run loaded again as it was (`POST /api/runs/load`): its settings and its plan, measuring
    /// nothing. A load the person stopped is no failure, as with `load`.
    func loadRun(_ id: String) async throws {
        do {
            try await api.loadRun(id: id)
        } catch let e as APIError where e.code == APIError.stopped {
            return
        }
    }

    /// The person read what came of the last load: the server's next state has it gone.
    func dismissLastLoad() async { try? await api.dismissLastLoad() }

    @discardableResult
    func setConfig(_ values: [String: JSON] = [:], reset: [String] = []) async throws -> ConfigState {
        let c = try await api.updateConfig(values: values, reset: reset)
        config = c
        return c
    }

    func setAutoPlan(_ on: Bool) async throws {
        config = try await api.updateConfig(autoPlan: on)
    }

    /// The plan into the settings; with `load`, the model opened on it when the server says it must
    /// be. A load the person stopped is no failure (the status line says so): the plan was applied,
    /// and the configuration is read again to show it.
    func applyPlan(load: Bool = false) async throws {
        do {
            config = try await api.applyPlan(load: load)
        } catch let e as APIError where load && e.code == APIError.stopped {
            config = try await api.config()
        }
    }

    // MARK: models

    /// Starts or resumes the entry, refused before a byte moves when what it still needs does not
    /// fit in the space the device has free.
    func download(_ entry: CatalogEntry) throws {
        if let why = downloader.spaceRefusal(entry) { throw APIError(status: 507, message: "\(entry.title): \(why)") }
        downloader.start(entry)
    }
    func cancelDownload(_ id: String) { downloader.cancel(id) }
    func dismissDownload(_ id: String) { downloader.dismiss(id) }

    /// Throws away what stopped downloads of the entry kept: the app's own resume data, and through
    /// the server, by catalog id, any `.part` of it in the models directory.
    func deletePartial(_ entry: CatalogEntry) async throws {
        downloader.discard(entry)
        do {
            try await api.deletePartial(id: entry.id)
        } catch {
            await refreshModels()
            throw error
        }
        await refreshModels()
    }

    /// The system woke the app for the download session: the handler runs once its events are in.
    func handleBackgroundDownloads(_ completion: @escaping () -> Void) {
        downloader.backgroundEventsFinished = completion
        downloader.reattach()
    }

    /// Deletes a model of the models folder, named as the listing names it (`Library.deleteName`):
    /// the server removes every file it groups under it, a split set whole or not at all, and
    /// refuses the model loaded or loading. The screen offers no delete during the app's own
    /// download of it, which the server does not see.
    func delete(name: String) async throws {
        do {
            try await api.deleteModel(name: name)
        } catch {
            await refreshModels()
            throw error
        }
        await refreshModels()
    }

    /// Copies a file the person picked into the models folder, where the server lists it. The copy
    /// lands under a hidden name first and replaces a same-named model only once it is whole, so an
    /// import that fails (no space, the picked file goes away) leaves the model that was there. A
    /// file picked from the models folder itself is already in place. Answers where it is.
    @discardableResult
    func importModel(from url: URL) async throws -> URL {
        let dest = paths.documents.appendingPathComponent(url.lastPathComponent)
        guard url.standardizedFileURL.resolvingSymlinksInPath() != dest.standardizedFileURL.resolvingSymlinksInPath()
        else { return dest }
        try await Task.detached(priority: .userInitiated) {
            let fm = FileManager.default
            let scoped = url.startAccessingSecurityScopedResource()
            defer { if scoped { url.stopAccessingSecurityScopedResource() } }
            // Not a .gguf name, and hidden: the server never lists a copy in progress.
            let partial = dest.deletingLastPathComponent().appendingPathComponent(".\(dest.lastPathComponent).importing")
            if fm.fileExists(atPath: partial.path) { try fm.removeItem(at: partial) }
            do {
                try fm.copyItem(at: url, to: partial)
                if fm.fileExists(atPath: dest.path) {
                    _ = try fm.replaceItemAt(dest, withItemAt: partial)
                } else {
                    try fm.moveItem(at: partial, to: dest)
                }
            } catch {
                try? fm.removeItem(at: partial)
                throw error
            }
        }.value
        await refreshModels()
        return dest
    }

    func hfSearch(_ query: String, token: String) async throws -> HFSearch { try await api.hfSearch(query: query, token: token) }
    func hfModels(_ repo: String, token: String) async throws -> HFModels { try await api.hfModels(repo: repo, token: token) }
    /// Uses a companion file that is used only where it is chosen, or stops using it: the next load reads it.
    func toggleCompanion(_ m: LocalModel) async throws {
        try await setConfig(m.chosen ? [:] : [m.settingKey: .string(m.path)], reset: m.chosen ? [m.settingKey] : [])
        await refreshModels()
    }

    func hfInspect(_ repo: String, name: String, token: String, projector: Bool = true) async throws -> HFFacts {
        try await api.hfInspect(repo: repo, name: name, token: token, projector: projector)
    }
    func inspectEntry(_ id: String) async throws -> ModelCheck { try await api.inspectEntry(id: id) }
    func discover() async throws -> [Advisor.Found] { try await api.discover() }

    /// Adds the model to the catalog and starts its download, as the other entries download;
    /// answers the entry's id, whose row the screen scrolls to.
    @discardableResult
    func hfAdd(_ repo: String, name: String, token: String, projector: Bool = true) async throws -> String {
        try await startAdded(try await api.hfAdd(repo: repo, name: name, token: token, projector: projector))
    }

    /// A direct https link to a gguf, made a catalog entry by the server (which checks the link
    /// and asks each shard's size), then downloaded here like any other entry from its `files`.
    @discardableResult
    func addURL(_ url: String) async throws -> String {
        try await startAdded(try await api.addURL(url))
    }

    private func startAdded(_ id: String) async throws -> String {
        await refreshModels()
        // An entry the app may not fetch (not https, a file name or a digest it refuses) is not
        // listed, so it is said rather than left waiting.
        guard let entry = models.catalog.first(where: { $0.id == id }) else {
            throw APIError(status: 0, message: Words.t("models.addedNotFetchable"))
        }
        // A refusal (no space) throws back to the card that asked, which says why where the person looks.
        try download(entry)
        return id
    }

    func removeAdded(_ id: String) async throws {
        try await api.removeAdded(id: id)
        await refreshModels()
    }
}

/// The settings that are the app's own, never an engine parameter (docs/screens.md, Settings).
@MainActor
final class Preferences: ObservableObject {
    static let networkKeyAccount = "network-key"
    private let defaults = UserDefaults.standard

    /// Serve the engine on the local network, with the shown key, while the app is open.
    @Published var shareOnNetwork: Bool {
        didSet { defaults.set(shareOnNetwork, forKey: "shareOnNetwork") }
    }

    /// The port the person chose for the server, 0 for the server's own default. A preference, not a
    /// promise: the server moves past it when another program holds it (ListenPort). Kept under the
    /// key the launch argument `-BmoePort N` sets, so a simulator run can still pick one.
    @Published var port: Int {
        didSet { defaults.set(port, forKey: "BmoePort") }
    }

    /// How the app looks: "system" (the device's appearance picks the palette) or one palette's id,
    /// as on the web UI. Only ever one of `ThemeChoices.app.choices`.
    @Published var theme: String {
        didSet {
            defaults.set(theme, forKey: "theme")
            Palette.choice = theme
        }
    }

    init() {
        shareOnNetwork = defaults.bool(forKey: "shareOnNetwork")
        port = ListenPort.chosen(String(defaults.integer(forKey: "BmoePort"))) ?? 0
        // Recording is the server's now, which keeps the choice itself.
        defaults.removeObject(forKey: "metricsCSV")
        // Read back through the rule, which carries the old "light" and "dark" over to their
        // palettes, and stored again so the old value is gone.
        theme = ThemeChoices.app.restore(defaults.string(forKey: "theme"))
        defaults.set(theme, forKey: "theme")
        Palette.choice = theme
    }
}
