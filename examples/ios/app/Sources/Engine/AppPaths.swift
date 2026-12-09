import Foundation

/// Where everything of the app lives on the device. The server compiles no path in: the app hands
/// it these at launch (docs/application-framework.md).
struct AppPaths {
    /// Models and metrics files: the folder the Files app and the Finder show for this app, so a
    /// model can be copied in and a CSV copied out. Kept out of the device's backup: a model is
    /// tens of gigabytes that can be downloaded again.
    let documents: URL
    /// The server's settings and its added catalog entries.
    let data: URL
    /// What the app kept of its conversations before the server held them: moved once, then empty.
    let conversations: URL
    let metrics: URL
    /// What a broken-off download keeps to resume from.
    let downloads: URL
    /// The catalog the server lists, shipped inside the app.
    let catalog: URL?
    /// The publishers the server discovers models from (`GET /api/discover`), shipped inside the app.
    let sources: URL?

    static let current: AppPaths = {
        let fm = FileManager.default
        let documents = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let support = fm.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("BigMoeOnEdge")
        let paths = AppPaths(
            documents: documents, data: support, conversations: support.appendingPathComponent("conversations"),
            metrics: documents.appendingPathComponent("Metrics"), downloads: support.appendingPathComponent("downloads"),
            catalog: Bundle.main.url(forResource: "models", withExtension: "json"),
            sources: Bundle.main.url(forResource: "sources", withExtension: "json"))
        for dir in [paths.documents, paths.data, paths.metrics, paths.downloads] {
            try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        }
        var noBackup = URLResourceValues()
        noBackup.isExcludedFromBackup = true
        var docs = documents
        try? docs.setResourceValues(noBackup)
        return paths
    }()
}
