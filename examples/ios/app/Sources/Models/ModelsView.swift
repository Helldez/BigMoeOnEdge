import BmoeKit
import SwiftUI

/// Models (docs/screens.md): what is on this device, how to get a model onto it, and which one is
/// loaded. In that order of need: the search of Hugging Face first (the list below is what this
/// phone is offered, never all there is); "For this phone", the catalog's models and the ones the
/// server discovered, each checked against this device and ordered as the web UI's advisor orders
/// them (`Advisor`); then "Your models", where the files the server lists and the catalog's entries
/// are merged by file (`Library.rows`), each row in one state with one primary action. The server
/// says what every file is and how it runs here; the app moves the bytes.
struct ModelsView: View {
    @EnvironmentObject private var engine: Engine
    @EnvironmentObject private var nav: Navigator
    @EnvironmentObject private var advisor: AdvisorStore
    /// The advisor row opened to its detail, nil when none is.
    @State private var opened: String?
    /// The rows that would be slow or not fit here are shown too.
    @State private var showAll = false
    @State private var failure: String?
    @State private var importing = false
    @State private var busy: Set<String> = []
    @State private var confirmDelete: PendingDelete?
    /// The entry the person just started: its row is scrolled to, now and again when it lands.
    @State private var followed: String?

    /// A delete waiting for its second press.
    struct PendingDelete: Identifiable {
        let name: String
        let title: String
        let files: Int
        let bytes: Int64
        var id: String { name }
    }

    private var split: (models: [LocalModel], companions: [LocalModel]) {
        // Projectors and draft heads (by their headers) are no model to load: listed apart, after the models.
        FileRole.split(engine.models.local) { $0.role }
    }

    private var rows: [Library.Row] {
        Library.rows(engine.models, local: split.models, downloading: engine.downloading, partials: engine.partials,
                     loadedPath: engine.info?.model?.path)
    }

    var body: some View {
        let rows = self.rows
        let yours = rows.filter { !$0.suggested }
        let suggested = rows.filter(\.suggested)
        let companions = split.companions
        let setup = showSetup(yours: yours, companions: companions)
        ScrollViewReader { proxy in
            Page {
                if let failure {
                    Banner(text: failure, color: Palette.err) {
                        Button(Words.t("action.dismiss")) { self.failure = nil }.buttonStyle(.appSecondary)
                    }
                }
                if setup {
                    SetupView(rows: rows, importFile: { importing = true })
                } else {
                    // A load that did not open the model is said by the status line, on every screen.
                    LoadStages()
                    loadedElsewhere(rows)
                    if !engine.modelsListed {
                        Text(engine.serverUp ? Words.t("status.connecting") : Words.t("buddy.unreachable"))
                            .font(.ui(15)).foregroundStyle(Palette.muted)
                    } else if yours.isEmpty, companions.isEmpty, engine.info?.model == nil {
                        firstModel(suggested)
                    } else {
                        // Finding a model is what a person comes here for once they have one: first, above the list.
                        SectionTitle(Words.t("models.another"))
                        HuggingFaceSection(onAdded: follow)
                        // The catalog's suggestions are in this list, set against this phone.
                        forThisPhone(rows)
                        SectionTitle(Words.t("models.yours"), trailing: "\(yours.count)")
                        ForEach(yours) { r in row(r).id(r.id) }
                        if !companions.isEmpty { companionFold(companions) }
                        // The runs made here, each loadable again as it ran: one tap, nothing measured again.
                        RecentRuns(title: Words.t("models.runs"), onFailure: { failure = $0 })
                        otherModel
                    }
                    whereModelsLive
                }
            }
            .onChange(of: followed) { _ in scroll(proxy, rows) }
            // A download that lands moves from the catalog's row to the file's: follow it there.
            .onChange(of: rows.map(\.id)) { _ in scroll(proxy, self.rows) }
        }
        .refreshable {
            await engine.refreshModels()
            await advisor.discover(engine: engine)
        }
        .task {
            await engine.refreshModels()
            await advisor.discover(engine: engine)
        }
        // Speeds are priced from the device's measurement and set right by the answers it timed: a
        // new measurement (the first load measures) or a finished answer asks again.
        .onAppear { advisor.measuredAs(measurementKey, ids: offeredIDs, engine: engine) }
        .onChange(of: measurementKey) { advisor.measuredAs($0, ids: offeredIDs, engine: engine) }
        .onChange(of: offeredIDs) { advisor.want($0, engine: engine) }
        .onChange(of: engine.discoveries) { _ in Task { await advisor.discover(engine: engine) } }
        .onAppear { nav.setupShowing = setup }
        .onChange(of: setup) { nav.setupShowing = $0 }
        .ggufImporter(isPresented: $importing) { url in run("import") { try await engine.importModel(from: url) } }
        .confirmationDialog("Delete this model?", isPresented: Binding(get: { confirmDelete != nil }, set: { if !$0 { confirmDelete = nil } }),
                            titleVisibility: .visible, presenting: confirmDelete)
        { d in
            Button("Delete \(d.files > 1 ? "all \(d.files) files" : d.title)", role: .destructive) {
                run("del:\(d.name)") { try await engine.delete(name: d.name) }
            }
            Button(Words.t("action.keep"), role: .cancel) {}
        } message: { d in
            Text("\(ByteText.format(d.bytes)) is removed from this device.")
        }
    }

    private func follow(_ id: String) { followed = id }

    // MARK: for this phone

    /// What the answers were priced with: the plan the server holds and the answers timed since.
    private var measurementKey: String {
        guard let p = engine.plan, p.available, !p.none else { return "" }
        return "\(p.model)|\(engine.turnsDone)"
    }

    /// The families found at the server's sources that the catalog does not already offer.
    private var found: [Advisor.Found] { Advisor.Found.notIn(engine.models.catalog, advisor.discovered) }

    /// Every model offered: the catalog's, then the found ones.
    private var offeredIDs: [String] { engine.models.catalog.map(\.id) + found.map(\.id) }

    @ViewBuilder
    private func forThisPhone(_ library: [Library.Row]) -> some View {
        let found = self.found
        let entries = engine.models.catalog.map { Advisor.Row(id: $0.id, title: $0.title, quant: $0.quant, bytes: $0.bytes, check: advisor.check($0.id)) }
            + found.map { Advisor.Row(id: $0.id, title: $0.title, quant: $0.quant, bytes: $0.bytes, check: advisor.check($0.id)) }
        if !entries.isEmpty {
            let list = Advisor.list(entries)
            let shown = showAll ? list.all : list.good
            let hidden = list.all.count - list.good.count
            let byEntry = Dictionary(library.compactMap { r in r.entry.map { ($0.id, r) } }, uniquingKeysWith: { a, _ in a })
            let foundByID = Dictionary(found.map { ($0.id, $0) }, uniquingKeysWith: { a, _ in a })
            SectionTitle(Words.t("advisor.title"))
            Text(Words.t("advisor.lead"))
                .font(.ui(13)).foregroundStyle(Palette.muted)
            VStack(alignment: .leading, spacing: 0) {
                ForEach(Array(shown.enumerated()), id: \.element.id) { i, r in
                    if i > 0 { Divider().overlay(Palette.line) }
                    advisorRow(r, library: byEntry[r.id], found: foundByID[r.id])
                }
            }
            .card(padding: Grid.s)
            if hidden > 0 || showAll {
                Button(showAll ? Words.t("advisor.showGood") : Words.t("advisor.showAll", ["n": hidden])) {
                    withAnimation { showAll.toggle() }
                }
                .buttonStyle(.appSecondary)
            }
        }
    }

    private func advisorRow(_ r: Advisor.Row, library: Library.Row?, found: Advisor.Found?) -> some View {
        let state = advisor.checks[r.id]
        let isOpen = opened == r.id
        return VStack(alignment: .leading, spacing: Grid.s) {
            HStack(alignment: .center, spacing: Grid.s) {
                Button {
                    withAnimation { opened = isOpen ? nil : r.id }
                } label: {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(r.name).font(.ui(16, weight: .semibold)).foregroundStyle(Palette.text).lineLimit(2)
                            .multilineTextAlignment(.leading)
                        Text(r.detail).font(.figure(13)).foregroundStyle(Palette.muted)
                        HStack(spacing: 6) {
                            if let c = r.check {
                                Text(Advisor.Fit(c).word).foregroundStyle(r.tone == "err" ? Palette.err : Palette.text)
                            } else if case .failed = state {
                                Text(Words.t("advisor.notChecked")).foregroundStyle(Palette.muted)
                            } else {
                                ProgressView().controlSize(.mini).tint(Palette.muted)
                            }
                            if let speed = r.speedText {
                                Text("·").foregroundStyle(Palette.muted)
                                Text(speed).foregroundStyle(r.tokS != nil ? Palette.text : Palette.muted)
                            }
                        }
                        .font(.ui(13))
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityHint(isOpen ? "Hides what the server said" : "Shows what the server said about it here")
                advisorAction(r, library: library, found: found)
            }
            if isOpen { advisorDetail(r, state) }
            // A download that failed before a byte landed leaves no row in Your models: its failure
            // is said beside the Get that started it.
            if let e = library?.entry, library?.local == nil, case let .failed(why) = engine.downloads[e.id]?.state {
                Banner(text: why, color: Palette.err) {
                    Button(Words.t("action.dismiss")) { engine.dismissDownload(e.id) }.buttonStyle(.appSecondary)
                }
            }
        }
        .padding(.vertical, Grid.s)
    }

    /// What the server said about it here, as it said it.
    @ViewBuilder
    private func advisorDetail(_ r: Advisor.Row, _ state: CheckState?) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            switch state {
            case let .done(c):
                Text(c.sentence).font(.ui(15)).foregroundStyle(FitTone(tone: c.tone) == .err ? Palette.err : Palette.text)
                ForEach(Advisor.notes(c), id: \.self) { Text($0).font(.ui(13)).foregroundStyle(Palette.muted) }
            case .failed:
                Text(Words.t("advisor.failed")).font(.ui(13)).foregroundStyle(Palette.muted)
            default:
                Text(Words.t("advisor.checking")).font(.ui(13)).foregroundStyle(Palette.muted)
            }
        }
        .fixedSize(horizontal: false, vertical: true)
    }

    /// The row's one action, by the state the library gives its entry: what Your models offers in full.
    @ViewBuilder
    private func advisorAction(_ r: Advisor.Row, library: Library.Row?, found: Advisor.Found?) -> some View {
        if let found {
            Button(Words.t("advisor.get")) { getFound(found, check: r.check) }
                .buttonStyle(.appPrimary)
                .disabled(busy.contains("dl:\(found.id)") || !engine.serverUp)
                .accessibilityLabel("\(Words.t("advisor.get")) \(r.name), \(ByteText.format(r.bytes))")
        } else if let library, let e = library.entry {
            switch library.state {
            case .loaded:
                Text(Words.t("advisor.loaded")).font(.ui(13)).foregroundStyle(Palette.ok)
            case .onDevice:
                if let m = library.local {
                    Button(Words.t("models.load")) { run("load:\(m.path)") { try await engine.load(m.path) } }
                        .buttonStyle(.appSecondary)
                        .disabled(engine.loading || !engine.serverUp || busy.contains("load:\(m.path)"))
                } else {
                    Text(Words.t("advisor.onDisk")).font(.ui(13)).foregroundStyle(Palette.muted)
                }
            case .downloading:
                let p = engine.downloads[e.id]
                Text(p.map { $0.total > 0 ? "\(Int($0.fraction * 100))%" : Words.t("advisor.downloading") } ?? Words.t("advisor.downloading"))
                    .font(.figure(13)).foregroundStyle(Palette.accent)
            case .partial:
                Button(Words.t("advisor.resume")) { download(e) }.buttonStyle(.appPrimary)
            case .available, .incomplete:
                Button(Words.t("advisor.get")) { download(e) }.buttonStyle(.appPrimary)
                    .accessibilityLabel("\(Words.t("advisor.get")) \(r.name), \(ByteText.format(e.bytes))")
            }
        }
    }

    /// A found family is added as the variant its check picked for this phone (the variant shown
    /// before the check answers), then downloaded like any other entry.
    private func getFound(_ f: Advisor.Found, check: ModelCheck?) {
        let add = f.addRequest(check)
        // Without a projector: the size and the speed its row shows are the model's alone.
        run("dl:\(f.id)") {
            let id = try await engine.hfAdd(add.repo, name: add.name, token: "", projector: false)
            follow(id)
        }
    }

    /// The first run takes the screen while the phone has no model and none is coming, and keeps
    /// it from its Download until the conversation opens; Skip or More models leave it.
    private func showSetup(yours: [Library.Row], companions: [LocalModel]) -> Bool {
        guard engine.modelsListed, !nav.setupDismissed else { return false }
        return nav.setupEntry != nil || (yours.isEmpty && companions.isEmpty)
    }

    private func scroll(_ proxy: ScrollViewProxy, _ rows: [Library.Row]) {
        guard let followed, let r = rows.first(where: { $0.entry?.id == followed }) else { return }
        withAnimation { proxy.scrollTo(r.id, anchor: .center) }
    }

    /// A model opened from outside the listed folders has no row to carry Unload and Go to Chat.
    @ViewBuilder
    private func loadedElsewhere(_ rows: [Library.Row]) -> some View {
        if let m = engine.info?.model, !rows.contains(where: { $0.state == .loaded }) {
            Banner(text: "\(Words.t("models.loaded")) \(m.name)", color: Palette.ok) {
                HStack(spacing: Grid.s) {
                    Button(Words.t("models.unload")) { run("unload") { try await engine.unload() } }.buttonStyle(.appSecondary)
                    Button(Words.t("models.goToChat")) { nav.open(.chat) }.buttonStyle(.appPrimary)
                }
            }
        }
    }

    // MARK: nothing here yet

    /// With nothing on the device and nothing coming: the three steps to a first model.
    private func firstModel(_ suggested: [Library.Row]) -> some View {
        VStack(alignment: .leading, spacing: Grid.m) {
            Text(Words.t("models.first")).font(.display(22)).foregroundStyle(Palette.text)
            VStack(alignment: .leading, spacing: 6) {
                step(1, "Find a model", "search by name, or paste a repository.")
                step(2, "Check it fits here", "the server reads its header and sets it against this device, before any download.")
                step(3, "Download, then Load", "Load appears on its row in Your models.")
            }
            HuggingFaceSection(onAdded: follow)
            if !suggested.isEmpty {
                Text("Or start from a suggestion").font(.ui(16, bold: true)).foregroundStyle(Palette.text)
                ForEach(suggested) { r in
                    if let e = r.entry {
                        Button("Download \(e.title)\(e.quant.isEmpty ? "" : " (\(e.quant))"), \(ByteText.format(e.bytes))") {
                            download(e)
                        }
                        .buttonStyle(.appSecondary)
                        // A suggestion whose download failed before a byte landed is still one: its
                        // failure is said beside the button that started it.
                        if case let .failed(why) = engine.downloads[e.id]?.state {
                            Banner(text: "\(e.title): \(why)", color: Palette.err) {
                                Button(Words.t("action.dismiss")) { engine.dismissDownload(e.id) }.buttonStyle(.appSecondary)
                            }
                        }
                    }
                }
            }
            otherModel
        }
    }

    private func step(_ n: Int, _ what: String, _ how: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: Grid.s) {
            Text("\(n)").font(.ui(16, bold: true)).foregroundStyle(Palette.accentInk)
            (Text(what).bold() + Text(": " + how)).font(.ui(15)).foregroundStyle(Palette.text)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    // MARK: a row

    private func stateText(_ s: Library.RowState) -> (String, Color) {
        switch s {
        case .available: return (Words.t("models.state.available"), Palette.muted)
        case .downloading: return (Words.t("models.state.downloading"), Palette.accent)
        case .partial: return (Words.t("models.state.partial"), Palette.warn)
        case .onDevice: return (Words.t("models.state.on_disk"), Palette.ok)
        case .loaded: return (Words.t("models.state.loaded"), Palette.ok)
        case .incomplete: return (Words.t("models.state.incomplete"), Palette.err)
        }
    }

    private func row(_ r: Library.Row) -> some View {
        let m = r.local, e = r.entry
        let progress = e.flatMap { engine.downloads[$0.id] }
        let (label, colour) = stateText(r.state)
        let meta = metaLine(r)
        return VStack(alignment: .leading, spacing: Grid.s) {
            Text(r.title).font(.display(18)).foregroundStyle(Palette.text).lineLimit(2)
            HStack(spacing: 6) {
                if let q = e?.quant, !q.isEmpty { Badge(text: q) }
                Badge(text: label, color: colour)
                // How it runs is the header's to say: nothing while shards are missing or it is unread.
                if let m, m.complete, !m.arch.isEmpty {
                    Badge(text: m.streamable ? "streams" : "plain mmap", color: m.streamable ? Palette.accent : Palette.warn)
                }
                if e?.added == true { Badge(text: "added") }
            }
            Text(meta).font(.ui(13)).foregroundStyle(Palette.muted).lineLimit(3)
            if let blurb = e?.blurb, !blurb.isEmpty, m == nil { Text(blurb).font(.ui(15)).foregroundStyle(Palette.muted) }
            if r.state == .downloading, let p = progress {
                Meter(fraction: p.fraction)
                Text(p.checking ? "Checking the file against the catalog's SHA-256…"
                    : p.total > 0 ? "\(ByteText.format(p.received)) of \(ByteText.format(p.total))" : ByteText.format(p.received))
                    .font(.ui(13)).foregroundStyle(Palette.muted)
            } else if r.state == .partial, let got = r.partialBytes, let e, e.bytes > 0 {
                // Stopped by a failure, a cancel or a relaunch: what is on the device already.
                Meter(fraction: min(1, Double(got) / Double(e.bytes)))
            }
            if let e, case let .failed(why) = progress?.state {
                Banner(text: why, color: Palette.err) {
                    Button(Words.t("action.dismiss")) { engine.dismissDownload(e.id) }.buttonStyle(.appSecondary)
                }
            }
            actions(r)
        }
        .card()
        .overlay(RoundedRectangle(cornerRadius: Grid.radius, style: .continuous).strokeBorder(e != nil && e?.id == followed ? Palette.accent : .clear, lineWidth: Grid.line))
    }

    /// Size, architecture, shards, the file's own name where the title is another, and where it sits.
    private func metaLine(_ r: Library.Row) -> String {
        var parts: [String] = []
        if let m = r.local {
            parts = [ByteText.format(m.bytes), m.arch, m.shards > 1 ? "\(m.shards) shards" : "", m.name != r.title ? m.name : "",
                     m.folder.isEmpty ? "" : "in \(m.folder)", m.dir != engine.models.modelsDir ? "in \(m.dir)" : ""]
        } else if let e = r.entry {
            parts = [ByteText.format(e.bytes), e.note, e.file]
        }
        return parts.filter { !$0.isEmpty }.joined(separator: ", ")
    }

    @ViewBuilder
    private func actions(_ r: Library.Row) -> some View {
        let m = r.local, e = r.entry
        // Wraps on a narrow screen rather than squeezing the labels.
        VStack(alignment: .leading, spacing: Grid.s) {
            HStack(spacing: Grid.s) {
                switch r.state {
                case .loaded:
                    if let m {
                        Button(Words.t("models.reload")) { run("load:\(m.path)") { try await engine.load(m.path) } }.buttonStyle(.appSecondary)
                            .disabled(engine.loading)
                    }
                    Button(Words.t("models.unload")) { run("unload") { try await engine.unload() } }.buttonStyle(.appSecondary)
                    Button(Words.t("models.goToChat")) { nav.open(.chat) }.buttonStyle(.appPrimary)
                case .onDevice:
                    if let m {
                        Button(Words.t("models.load")) { run("load:\(m.path)") { try await engine.load(m.path) } }
                            .buttonStyle(.appPrimary)
                            .disabled(engine.loading || !engine.serverUp || busy.contains("load:\(m.path)"))
                    }
                case .downloading:
                    if let e { Button(Words.t("action.cancel")) { engine.cancelDownload(e.id) }.buttonStyle(.appDestructive) }
                case .partial, .available, .incomplete:
                    if let e {
                        Button(r.partialBytes.map { ByteText.resume(received: $0, total: e.bytes) } ?? Words.t("hf.download")) { download(e) }
                            .buttonStyle(.appPrimary)
                    }
                }
            }
            HStack(spacing: Grid.s) {
                if r.partialBytes != nil, r.state == .partial, let e {
                    // The one action that throws the bytes away: Cancel keeps them.
                    Button(Words.t("models.deletePartial")) { run("part:\(e.id)") { try await engine.deletePartial(e) } }
                        .buttonStyle(.appDestructive)
                }
                if let name = r.deleteName, let m, r.state != .loaded, r.state != .downloading {
                    Button(Words.t("models.deleteAsk")) {
                        confirmDelete = PendingDelete(name: name, title: r.title, files: m.files.count, bytes: m.bytes)
                    }
                    .buttonStyle(.appDestructive)
                }
                if let e, e.added, r.state != .downloading {
                    // Off the list; the files stay.
                    Button(Words.t("models.forget")) { run("rm:\(e.id)") { try await engine.removeAdded(e.id) } }.buttonStyle(.appSecondary)
                }
            }
        }
        .disabled(!busy.isEmpty)
    }

    private func download(_ e: CatalogEntry) {
        followed = e.id
        do { try engine.download(e) } catch { failure = error.localizedDescription }
    }

    // MARK: companions, other models, where they live

    private func companionFold(_ companions: [LocalModel]) -> some View {
        Fold(title: Words.tp("models.companions", companions.count)) {
            ForEach(companions) { m in
                VStack(alignment: .leading, spacing: 6) {
                    HStack(alignment: .firstTextBaseline) {
                        Text(m.name).font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text).lineLimit(2)
                        Spacer()
                        if m.chosen { Badge(text: Words.t("models.adapter.used"), color: Palette.ok) }
                        Badge(text: FileRole.label(m.role))
                    }
                    Text([ByteText.format(m.bytes), FileRole.goesWith(m.goesWith, fits: m.fits), m.folder.isEmpty ? "" : "in \(m.folder)"].filter { !$0.isEmpty }
                        .joined(separator: ", "))
                        .font(.ui(13)).foregroundStyle(Palette.muted)
                    if !m.settingKey.isEmpty {
                        Text(Words.t("models.adapter.help")).font(.ui(13)).foregroundStyle(Palette.muted)
                    }
                    HStack(spacing: Grid.s) {
                        if !m.settingKey.isEmpty, m.chosen || m.goesWith?.isEmpty == false {
                            Button(m.chosen ? Words.t("models.adapter.stop") : Words.t("models.adapter.use")) {
                                run("use:\(m.path)") { try await engine.toggleCompanion(m) }
                            }
                            .buttonStyle(.appSecondary)
                        }
                        if let name = Library.deleteName(m, modelsDir: engine.models.modelsDir) {
                            Button(Words.t("models.deleteAsk")) { confirmDelete = PendingDelete(name: name, title: m.name, files: m.files.count, bytes: m.bytes) }
                                .buttonStyle(.appDestructive)
                        }
                    }
                    .disabled(!busy.isEmpty)
                }
                .padding(.vertical, 6)
            }
        }
    }

    private var otherModel: some View {
        VStack(alignment: .leading, spacing: Grid.m) {
            Text("Any other model").font(.ui(16, bold: true)).foregroundStyle(Palette.text)
            UrlImportSection(onAdded: follow)
            Text("Or a .gguf already on this device, in Files or iCloud Drive, copied into the app's folder.")
                .font(.ui(15)).foregroundStyle(Palette.muted)
            Button("Import a file") { importing = true }.buttonStyle(.appSecondary).disabled(!busy.isEmpty)
        }
        .card()
    }

    private var whereModelsLive: some View {
        let list = engine.models
        return Fold(title: Words.t("models.where")) {
            VStack(alignment: .leading, spacing: Grid.s) {
                Text("Downloads land in the app's folder, which the Files app and the Finder show; a .gguf copied there "
                    + "(or into a folder directly inside it) is listed too.")
                    .font(.ui(12)).foregroundStyle(Palette.muted)
                if !list.modelsDir.isEmpty { Text(list.modelsDir).font(.code).foregroundStyle(Palette.text).textSelection(.enabled) }
                if !list.scanDirs.isEmpty {
                    Text(Words.t("folders.alsoListed")).font(.ui(12)).foregroundStyle(Palette.muted)
                    ForEach(list.scanDirs, id: \.self) { Text($0).font(.code).foregroundStyle(Palette.text).textSelection(.enabled) }
                }
            }
        }
    }

    private func run(_ key: String, _ action: @escaping () async throws -> Void) {
        busy.insert(key)
        Task {
            do { try await action() } catch { failure = error.localizedDescription }
            busy.remove(key)
        }
    }
}

/// Any other model: a direct https link to a gguf, or to any shard of a split set. The server
/// checks the link, asks the sizes and makes it a catalog entry (`POST /api/models/url`); the app
/// then downloads the entry's files like any other. Nothing here reads the link beyond trimming it.
struct UrlImportSection: View {
    @EnvironmentObject private var engine: Engine
    var onAdded: (String) -> Void
    @State private var url = ""
    @State private var working = false
    @State private var failure: String?

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            AppField(placeholder: "https://.../model.gguf", text: $url, mono: true)
                .textInputAutocapitalization(.never)
                .autocorrectionDisabled()
                .keyboardType(.URL)
                .onSubmit(add)
            HStack(spacing: Grid.s) {
                Button(working ? Words.t("url.checking") : Words.t("hf.download"), action: add).buttonStyle(.appPrimary)
                    .disabled(url.trimmingCharacters(in: .whitespaces).isEmpty || working || !engine.serverUp)
                if working { ProgressView().tint(Palette.accent) }
            }
            Text("A link to one file, or to any shard of a split set (the other shards are fetched beside it). It is "
                + "added to Your models and downloads like any other.")
                .font(.ui(12)).foregroundStyle(Palette.muted)
            if let failure { Banner(text: failure, color: Palette.err) }
        }
    }

    private func add() {
        working = true
        failure = nil
        Task {
            do {
                let id = try await engine.addURL(url)
                url = ""
                onAdded(id)
            } catch {
                failure = error.localizedDescription
            }
            working = false
        }
    }
}

/// From Hugging Face (docs/screens.md, Models), as four steps: Find (a name searched, or a
/// repository listed), Pick (one of its models), Check (the server reads its header against this
/// device), Download (it becomes a catalog entry and its download starts). The verdict's headline
/// and its colour are the server's (`verdict.headline`, `verdict.fit`); nothing here keeps a threshold.
struct HuggingFaceSection: View {
    @EnvironmentObject private var engine: Engine
    var onAdded: (String) -> Void
    @State private var query = ""
    @State private var token = ""
    @State private var showToken = false
    @State private var hits: HFSearch?
    @State private var listing: HFModels?
    @State private var selected = ""
    @State private var facts: HFFacts?
    /// The model's projector, where the repository has one: downloaded with it unless the person says not.
    @State private var projector = true
    @State private var added = ""
    @State private var working: String?
    @State private var failure: String?
    @State private var companionsOpen = false

    static var steps: [String] { [Words.t("hf.step.find"), Words.t("hf.step.pick"), Words.t("hf.step.check"), Words.t("hf.step.download")] }

    /// Where the person is: what they have, not what they last pressed.
    private var step: Int {
        let chosen = listing?.models.contains { $0.name == selected } == true
        if !added.isEmpty || (facts != nil && chosen) { return 3 }
        if chosen { return 2 }
        return listing != nil || hits != nil ? 1 : 0
    }

    var body: some View {
        VStack(alignment: .leading, spacing: Grid.m) {
            Text(Words.t("hf.title")).font(.ui(16, bold: true)).foregroundStyle(Palette.text)
            Steps(labels: Self.steps, current: step)
            Text("A model's name to search for, or a repository id or URL. The server lists the repository's gguf files, "
                + "reads the header of the one you pick before any download, and says whether it fits here.")
                .font(.ui(12)).foregroundStyle(Palette.muted)
            AppField(placeholder: "A model's name, owner/repo, or its URL", text: $query, mono: true)
                .textInputAutocapitalization(.never)
                .autocorrectionDisabled()
                .onSubmit(find)
            HStack(spacing: Grid.s) {
                Button(working == "find" ? Words.t("hf.looking") : Words.t("hf.find"), action: find).buttonStyle(.appPrimary)
                    .disabled(query.trimmingCharacters(in: .whitespaces).isEmpty || working != nil || !engine.serverUp)
                Button(showToken ? Words.t("hf.token.hide") : Words.t("hf.token")) { showToken.toggle() }.buttonStyle(.appSecondary)
                if working != nil { ProgressView().tint(Palette.accent) }
            }
            if showToken {
                SecureField(Words.t("hf.token.label"), text: $token)
                    .font(.code)
                    .padding(10)
                    .box()
                Text(Words.t("hf.token.help")).font(.ui(12)).foregroundStyle(Palette.muted)
            }
            if let failure { Banner(text: failure, color: Palette.err) }
            if let hits, listing == nil { repos(hits) }
            if let listing { models(listing) }
            if let facts, let l = listing, let m = l.models.first(where: { $0.name == selected }) { verdict(facts, m) }
        }
        .card()
    }

    private func repos(_ s: HFSearch) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            Text(s.repos.isEmpty ? Words.t("hf.noMatch") : Words.t("hf.found"))
                .font(.ui(13)).foregroundStyle(Palette.muted)
            ForEach(s.repos) { r in
                Button { open(r.id) } label: {
                    HStack {
                        Text(r.id).font(.code).foregroundStyle(Palette.text).lineLimit(1)
                        Spacer()
                        if r.gated { Badge(text: "gated", color: Palette.warn) }
                        let updated = FileRole.isoDate(r.modified)
                        Text(updated.isEmpty ? "\(r.downloads)↓" : "\(r.downloads)↓, \(updated)").font(.ui(13)).foregroundStyle(Palette.muted)
                    }
                    .padding(10)
                    .box()
                }
            }
        }
    }

    private func models(_ l: HFModels) -> some View {
        VStack(alignment: .leading, spacing: Grid.s) {
            // The repository on a line of its own and the button under it, as on every UI: side by
            // side, a long id has no room on a phone.
            VStack(alignment: .leading, spacing: 6) {
                Text(l.repo).font(.code).foregroundStyle(Palette.text)
                if hits != nil { Button(Words.t("hf.back")) { listing = nil; facts = nil; selected = "" }.buttonStyle(.appSecondary) }
            }
            if l.models.isEmpty { Text("This repository holds no gguf.").font(.ui(15)).foregroundStyle(Palette.muted) }
            // Files whose names suggest a projector or a draft head go after the models, folded: the
            // name is only a hint, so they can still be checked, and the header then decides.
            let parts = FileRole.split(l.models) { $0.role }
            let companions = parts.companions
            ForEach(parts.models) { m in choice(m) }
            if !companions.isEmpty {
                Button {
                    withAnimation { companionsOpen.toggle() }
                } label: {
                    HStack(alignment: .firstTextBaseline) {
                        Text(Words.tp("hf.companions", companions.count))
                            .font(.ui(12)).foregroundStyle(Palette.muted).multilineTextAlignment(.leading)
                        Spacer()
                        Image(systemName: companionsOpen ? "chevron.up" : "chevron.down").foregroundStyle(Palette.muted)
                    }
                }
                if companionsOpen { ForEach(companions) { m in choice(m) } }
            }
            if !l.models.isEmpty {
                HStack(spacing: Grid.s) {
                    Button(working == "check" ? Words.t("hf.reading") : Words.t("hf.check")) { check(l.repo) }
                        .buttonStyle(.appPrimary)
                        .disabled(selected.isEmpty || working != nil)
                    if selected.isEmpty { Text(Words.t("hf.pickFirst")).font(.ui(12)).foregroundStyle(Palette.muted) }
                }
            }
        }
    }

    /// One model of the repository, picked with a tap.
    private func choice(_ m: HFModel) -> some View {
        let picked = m.name == selected
        return Button {
            selected = m.name
            projector = true
            facts = nil
            added = ""
        } label: {
            HStack(alignment: .firstTextBaseline, spacing: Grid.s) {
                Image(systemName: picked ? "largecircle.fill.circle" : "circle").foregroundStyle(picked ? Palette.accent : Palette.muted)
                VStack(alignment: .leading, spacing: 2) {
                    Text(m.name).font(.ui(15, weight: .semibold)).foregroundStyle(Palette.text).lineLimit(2)
                        .multilineTextAlignment(.leading)
                    HStack(spacing: 6) {
                        Text([m.quant, ByteText.format(m.bytes), m.count > 1 ? "\(m.count) shards" : ""].filter { !$0.isEmpty }
                            .joined(separator: ", "))
                            .font(.ui(13)).foregroundStyle(Palette.muted)
                        if !m.complete { Badge(text: "incomplete", color: Palette.err) }
                    }
                }
                Spacer(minLength: 0)
            }
            .padding(10)
            .background(RoundedRectangle(cornerRadius: Grid.small, style: .continuous).fill(picked ? Palette.accentTint : .clear))
            .overlay(RoundedRectangle(cornerRadius: Grid.small, style: .continuous).strokeBorder(picked ? Palette.accent : Palette.line, lineWidth: 1))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
    }

    /// The server's verdict first, coloured by its code, then the facts it read, then Download.
    private func verdict(_ f: HFFacts, _ m: HFModel) -> some View {
        let tone = f.tone.color
        return VStack(alignment: .leading, spacing: Grid.s) {
            Text(f.headline.isEmpty ? f.mode : f.headline).font(.display(18)).foregroundStyle(tone ?? Palette.text)
                .fixedSize(horizontal: false, vertical: true)
            HStack(spacing: Grid.s) {
                Badge(text: f.mode, color: tone ?? Palette.muted)
                if FileRole.isCompanion(f.role) { Badge(text: FileRole.label(f.role)) }
            }
            if f.readable {
                fact(Words.t("hf.fact.arch"), f.arch.isEmpty ? "?" : f.arch)
                fact(Words.t("hf.fact.experts"), f.isMoE ? Words.t("hf.fact.experts.value", ["n": f.nExpert, "used": f.nExpertUsed]) : Words.t("hf.fact.dense"))
                if f.streamable {
                    fact(Words.t("hf.fact.layers"), Words.t("hf.fact.layers.value", ["n": f.nLayer, "moe": f.nMoeLayer]))
                    fact(Words.t("hf.fact.resident"), ByteText.format(f.denseBytes))
                    fact(Words.t("hf.fact.flash"), Words.t("hf.fact.flash.value", ["size": ByteText.format(f.expertBytes), "token": ByteText.format(f.tokenCycleBytes)]))
                }
                fact(Words.t("hf.fact.disk"), f.files > 1 ? Words.t("hf.fact.disk.files", ["size": ByteText.format(f.bytes), "n": f.files]) : ByteText.format(f.bytes))
            }
            if !f.refusal.isEmpty { Text(f.refusal).font(.ui(12)).foregroundStyle(Palette.warn) }
            if !f.memory.isEmpty { Text(f.memory).font(.ui(12)).foregroundStyle(Palette.muted) }
            if !f.disk.isEmpty { Text(f.disk).font(.ui(12)).foregroundStyle(f.downloadable ? Palette.muted : Palette.err) }
            if m.projectorBytes > 0, added.isEmpty {
                // Checked again on a change: what the disk must hold is the server's to say.
                Toggle(Words.t("hf.projector", ["size": ByteText.format(m.projectorBytes)]),
                       isOn: Binding(get: { projector }, set: { projector = $0; check(listing?.repo ?? "") }))
                    .font(.ui(13)).foregroundStyle(Palette.text).tint(Palette.accent)
                    .disabled(working != nil)
            }
            if !added.isEmpty {
                HStack(spacing: Grid.s) {
                    Badge(text: Words.t("hf.downloading"), color: Palette.ok)
                    Text(Words.t("hf.downloading.help")).font(.ui(12)).foregroundStyle(Palette.muted)
                }
            } else {
                Button(working == "add" ? Words.t("hf.starting") : Words.t("hf.download")) { add(listing?.repo ?? "", m.name) }
                    .buttonStyle(.appPrimary)
                    .disabled(!f.downloadable || !m.complete || working != nil)
                if !m.complete {
                    Text(Words.t("hf.shardsMissing")).font(.ui(12)).foregroundStyle(Palette.muted)
                }
            }
        }
        .padding(12)
        .box(fill: Palette.bg, edge: tone ?? Palette.line)
        .fixedSize(horizontal: false, vertical: true)
    }

    private func fact(_ k: String, _ v: String) -> some View {
        HStack(alignment: .firstTextBaseline) {
            Text(k).font(.ui(12)).foregroundStyle(Palette.muted)
            Spacer()
            Text(v).font(.ui(13)).foregroundStyle(Palette.text).multilineTextAlignment(.trailing)
        }
    }

    private func find() {
        hits = nil
        open(query)
    }

    /// A repository is listed; text that is not one is searched for.
    private func open(_ text: String) {
        work("find") {
            facts = nil
            added = ""
            do {
                let l = try await engine.hfModels(text, token: token)
                listing = l
                companionsOpen = false
                // A URL that named a file preselects it; a repository with one model needs no choice.
                selected = !l.file.isEmpty && l.models.contains { $0.name == l.file } ? l.file : l.models.count == 1 ? l.models[0].name : ""
            } catch let e as APIError where e.code == APIError.notARepo {
                listing = nil
                selected = ""
                hits = try await engine.hfSearch(text, token: token)
            }
        }
    }

    private func check(_ repo: String) {
        let name = selected
        work("check") { facts = try await engine.hfInspect(repo, name: name, token: token, projector: projector) }
    }

    private func add(_ repo: String, _ name: String) {
        // "Downloading" only once the download has started: a refusal shows here instead.
        work("add") {
            let id = try await engine.hfAdd(repo, name: name, token: token, projector: projector)
            added = id
            onAdded(id)
        }
    }

    private func work(_ what: String, _ action: @escaping () async throws -> Void) {
        working = what
        failure = nil
        Task {
            do { try await action() } catch { failure = error.localizedDescription }
            working = nil
        }
    }
}

extension FitTone {
    /// The verdict's colour; none for a code this app does not know.
    var color: Color? {
        switch self {
        case .ok: return Palette.ok
        case .warn: return Palette.warn
        case .err: return Palette.err
        case .none: return nil
        }
    }
}
