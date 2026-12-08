import BmoeKit
import Foundation

/// What each model offered is on this phone, asked of the server and kept while the app runs, so
/// leaving Models and coming back does not ask again (the web UI's `stores/advisor.svelte.ts`): the
/// header check, the fit and, once this device was measured, the speed the plan prices it at. Asked
/// a few at a time, and asked again when the measurement the answers were priced with changes.
@MainActor
final class AdvisorStore: ObservableObject {
    @Published private(set) var checks: [String: CheckState] = [:]
    /// The models found at the server's sources (`GET /api/discover`); empty until asked.
    @Published private(set) var discovered: [Advisor.Found] = []

    // Each check is a few range requests of a header: four at a time keeps a long list moving
    // without opening a request per model at once.
    private static let parallel = 4
    private var queue: [String] = []
    private var running = 0
    private var measured = ""
    /// Bumped when the answers are forgotten: an answer asked before then is dropped, not kept.
    private var generation = 0

    func check(_ id: String) -> ModelCheck? {
        if case let .done(c) = checks[id] { return c }
        return nil
    }

    /// Ask for `ids` not asked yet.
    func want(_ ids: [String], engine: Engine) {
        for id in ids where checks[id] == nil && !queue.contains(id) { queue.append(id) }
        pump(engine)
    }

    /// Ask the server what its sources hold now. Discovery is an extra: the catalog and the search
    /// stand without it, so a failure leaves the last list.
    func discover(engine: Engine) async {
        guard let found = try? await engine.discover() else { return }
        discovered = found
    }

    /// The measurement the answers were priced with ("" before any): a new one, or a finished answer
    /// that sets the speeds right, forgets them, so the list is asked again with its new speeds.
    func measuredAs(_ key: String, ids: [String], engine: Engine) {
        // A plan missing for a moment (refreshed, a load that failed) is no new measurement.
        guard key != measured, !key.isEmpty else { return want(ids, engine: engine) }
        let had = !measured.isEmpty || !checks.isEmpty
        measured = key
        if had {
            // Every model is asked again, but the answers already there stay on screen meanwhile: a
            // load or an answer reprices the list, it does not blank it.
            generation += 1
            for id in checks.keys where !stale.contains(id) { stale.append(id) }
            queue = stale + queue.filter { !stale.contains($0) }
        }
        want(ids, engine: engine)
    }

    /// Answers priced before the latest measurement: asked again, shown until the new one lands.
    private var stale: [String] = []

    private func pump(_ engine: Engine) {
        while running < Self.parallel, !queue.isEmpty {
            let id = queue.removeFirst()
            let wasStale = stale.contains(id)
            if checks[id] != nil && !wasStale { continue }
            stale.removeAll { $0 == id }
            var again = false
            if wasStale, case .done = checks[id] { again = true }
            if !again { checks[id] = .pending }
            running += 1
            let asked = generation
            Task {
                var state: CheckState?
                do { state = .done(try await engine.inspectEntry(id)) } catch {
                    // A recheck that failed keeps the answer it had; a first check says it failed.
                    state = again ? nil : .failed(error.localizedDescription)
                }
                running -= 1
                // An answer priced before a newer measurement is dropped once the newer one asks again.
                if let state, asked == generation || !stale.contains(id) { checks[id] = state }
                pump(engine)
            }
        }
    }
}
