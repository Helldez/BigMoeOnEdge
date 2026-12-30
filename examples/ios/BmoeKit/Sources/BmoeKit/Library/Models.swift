import Foundation

/// A model the server found on this device (`GET /api/models`, `local`).
public struct LocalModel: Equatable, Sendable, Identifiable {
    public let name: String
    public let path: String
    /// The directory it was found in: the models directory, or one the app gave it to scan.
    public let dir: String
    /// The folder directly inside `dir` it sits in (a split set kept in a folder of its own), ""
    /// when it is in `dir` itself.
    public let folder: String
    public let bytes: Int64
    public let shards: Int
    /// Every file of the model that is present, in shard order: what a delete removes.
    public let files: [String]
    public let arch: String
    public let streamable: Bool
    public let complete: Bool
    /// What its header says it is for: `model`, `projector`, `draft`, `adapter`, `other`; "" when the header
    /// could not be read (`FileRole`).
    public let role: String
    /// A companion file: the models listed that it goes with; nil from a server that does not say.
    public let goesWith: [String]?
    /// The models a projector fits that no load pairs it with by itself: chosen in Settings.
    public let fits: [String]?
    /// A companion used only where it is chosen: the setting that names it, "" for the others.
    public let settingKey: String
    public let chosen: Bool
    public var id: String { path }

    public init(_ j: JSON) {
        name = j["name"].string(or: "")
        path = j["path"].string(or: "")
        dir = j["dir"].string(or: "")
        folder = j["folder"].string(or: "")
        bytes = j["bytes"].int64(or: 0)
        shards = j["shards"].int(or: 1)
        files = j["files"].strings
        arch = j["arch"].string(or: "")
        streamable = j["streamable"].bool(or: false)
        complete = j["complete"].bool(or: true)
        role = j["role"].string(or: "")
        goesWith = j["goes_with"].array?.map { $0.string(or: "") }
        fits = j["fits"].array?.map { $0.string(or: "") }
        settingKey = j["setting"]["key"].string(or: "")
        chosen = j["setting"]["chosen"].bool(or: false)
    }
}

/// What a gguf file is for, as the server reports it (`role`, docs/server-api.md, "Models"): a
/// model to chat with, or a companion file that only goes with one. The server decides, from the
/// header on this device and on inspect, from the name in a repository listing; this only names the
/// answer and keeps the companions apart so they do not read as models. The web UI and the Android
/// app do the same.
public enum FileRole {
    /// A file the server says is not a model to load. "" (an unreadable header) is not known to be one.
    public static func isCompanion(_ role: String) -> Bool { !role.isEmpty && role != "model" }

    public static func label(_ role: String) -> String {
        switch role {
        case "projector": return Words.t("role.projector")
        case "draft": return Words.t("role.draft")
        case "adapter": return Words.t("role.adapter")
        case "model": return Words.t("role.model")
        default: return Words.t("role.other")
        }
    }

    /// Which of the models listed a companion file goes with, in words; "" where the server does not say.
    /// Two are named and the rest counted. One it goes with by none of them but `fits` (a projector no
    /// load takes by itself) says so, and where a person chooses it.
    public static func goesWith(_ models: [String]?, fits: [String]? = nil) -> String {
        guard let models else { return "" }
        if !models.isEmpty { return naming(models, "models.companion.for", "models.companion.forMore") }
        if let fits, !fits.isEmpty { return naming(fits, "models.companion.fits", "models.companion.fitsMore") }
        return Words.t("models.companion.forNone")
    }

    /// The first models named in `one`, the rest counted in `more`. words-family: models.companion.
    private static func naming(_ models: [String], _ one: String, _ more: String) -> String {
        let named = 2
        let names = models.prefix(named).joined(separator: ", "), n = models.count - named
        return n > 0 ? Words.t(more, ["names": names, "n": n]) : Words.t(one, ["names": names])
    }

    /// The models first, the companion files after them, each in the order given.
    public static func split<T>(_ items: [T], role: (T) -> String) -> (models: [T], companions: [T]) {
        (items.filter { !isCompanion(role($0)) }, items.filter { isCompanion(role($0)) })
    }

    /// The date part of an ISO timestamp, "" when there is none.
    public static func isoDate(_ ts: String) -> String {
        ts.range(of: #"^\d{4}-\d{2}-\d{2}"#, options: .regularExpression) != nil ? String(ts.prefix(10)) : ""
    }
}

/// One file of a catalog entry, with the URL it is fetched from. Sizes are exact; 0 is a size the
/// host did not say (an entry made from a link whose `HEAD` answered none).
public struct CatalogFile: Equatable, Sendable, Codable, Hashable {
    public let name: String
    public let bytes: Int64
    public let url: String
    /// The digest a finished download must have, 64 lowercase hex digits; "" when the catalog names
    /// none, and the file is then taken as it came.
    public let sha256: String

    public init(name: String, bytes: Int64, url: String, sha256: String = "") {
        self.name = name
        self.bytes = bytes
        self.url = url
        self.sha256 = sha256
    }

    // A task in flight carries its entry's files (ModelDownloader's tag): one started by a build
    // from before the digest carries none, and still decodes.
    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        name = try c.decode(String.self, forKey: .name)
        bytes = try c.decode(Int64.self, forKey: .bytes)
        url = try c.decode(String.self, forKey: .url)
        sha256 = try c.decodeIfPresent(String.self, forKey: .sha256) ?? ""
    }

    /// 64 lowercase hex digits: a SHA-256 as the catalog spells it.
    public static func isSha256Hex(_ text: String) -> Bool {
        text.utf8.count == 64 && text.utf8.allSatisfy { (0x30...0x39).contains($0) || (0x61...0x66).contains($0) }
    }

    /// The app fetches a file itself, and only over https: the server allows plain http under an
    /// operator's mirror, which an app's transfers do not take.
    public static func isHTTPS(_ url: String) -> Bool {
        guard let u = URL(string: url), let host = u.host, !host.isEmpty else { return false }
        return u.scheme?.lowercased() == "https"
    }

    /// What the app writes, fetches and checks holds: a bare name, an https URL, a digest where
    /// there is one.
    public var isUsable: Bool {
        Self.isPlainName(name) && Self.isHTTPS(url) && (sha256.isEmpty || Self.isSha256Hex(sha256))
    }

    /// A catalog file name is a bare name: it is joined onto the models directory, so a separator,
    /// "." or ".." would name a file outside it. The server skips such a row as it loads the
    /// catalog; the app holds to the same rule rather than trust that it did.
    public static func isPlainName(_ name: String) -> Bool {
        !name.isEmpty && name != "." && name != ".." && !name.contains { "/\\:\0".contains($0) }
    }
}

/// One model the catalog offers, as `GET /api/models` lists it. The catalog is the server's data
/// file (`catalog/models.json`); on iOS the server has no `curl`, so the app fetches the files.
public struct CatalogEntry: Equatable, Sendable, Identifiable {
    public let id: String
    public let title: String
    public let quant: String
    public let blurb: String
    public let bytes: Int64
    /// The server's view of its own models directory: `on_disk`, `downloading`, `available`.
    public let serverStatus: String
    public let files: [CatalogFile]
    /// The first file's name: the one a model on the device is listed by.
    public var file: String { files[0].name }
    /// The catalog's line on the entry, where it has one.
    public let note: String
    /// Added from a repository or a link (`POST /api/hf/add`, `POST /api/models/url`): it can be
    /// forgotten; its files stay.
    public let added: Bool
    /// Bytes of it in the server's models directory, complete files and `.part` files alike, and
    /// whether a `.part` is there. Here the app downloads for itself and keeps what a stopped
    /// transfer owes as resume data instead (`ModelDownloader.partial`), so these describe only a
    /// `.part` that came from elsewhere.
    public let received: Int64
    public let partial: Bool

    public init?(_ j: JSON) {
        let files = (j["files"].array ?? []).map {
            CatalogFile(name: $0["name"].string(or: ""), bytes: $0["bytes"].int64(or: 0), url: $0["url"].string(or: ""),
                        sha256: $0["sha256"].string(or: "").lowercased())
        }
        // One file this app may not write, fetch or check drops the whole entry: half a split set
        // is no model.
        guard let id = j["id"].string, !files.isEmpty, files.allSatisfy(\.isUsable) else { return nil }
        self.id = id
        self.files = files
        title = j["title"].string(or: id)
        quant = j["quant"].string(or: "")
        blurb = j["blurb"].string(or: "")
        note = j["note"].string(or: "")
        bytes = j["bytes"].int64 ?? files.reduce(0) { $0 + $1.bytes }
        serverStatus = j["status"].string(or: "available")
        added = j["added"].bool(or: false)
        received = j["received"].int64(or: 0)
        partial = j["partial"].bool(or: false)
    }
}

public enum CatalogStatus: Sendable { case onDevice, downloading, available }

/// `GET /api/models`: the server's directories, what they hold, and the catalog.
public struct ModelsList: Equatable, Sendable {
    public let modelsDir: String
    public let scanDirs: [String]
    public let local: [LocalModel]
    public let catalog: [CatalogEntry]

    public init(_ j: JSON) {
        modelsDir = j["models_dir"].string(or: "")
        scanDirs = j["scan_dirs"].strings
        local = (j["local"].array ?? []).map(LocalModel.init)
        catalog = (j["catalog"].array ?? []).compactMap(CatalogEntry.init)
    }

    public static let empty = ModelsList(.object([:]))

    /// The on-device rule for a catalog entry, as the web UI reads it: the server answers for its
    /// own models directory (`on_disk` once every file of the entry is there, where its download
    /// puts them); the app adds what only it knows, the transfers in flight. A file of the same
    /// name elsewhere (a folder inside, a scan directory) is that file's own row, not the entry's.
    public func status(of e: CatalogEntry, downloading: Set<String>) -> CatalogStatus {
        if downloading.contains(e.id) { return .downloading }
        return e.serverStatus == "on_disk" ? .onDevice : .available
    }
}

/// How every screen writes a size: binary units, the web UI's `formatBytes` (ui/src/lib/format.ts)
/// to the character, so one file reads the same on the three UIs and beside the memory figures,
/// which are binary too. One decimal below 100 of a unit, none from 100 up, none for bytes; the
/// shared cases are ui/src/lib/parity.json.
public enum ByteText {
    static let units = ["B", "KiB", "MiB", "GiB", "TiB"]

    public static func format(_ bytes: Int64) -> String { format(Double(bytes)) }

    public static func format(_ bytes: Double) -> String {
        guard bytes.isFinite, bytes >= 0 else { return "?" }
        var v = bytes
        var u = 0
        while v >= 1024, u < units.count - 1 {
            v /= 1024
            u += 1
        }
        // The web's toFixed: a half rounds up (1.25 KiB to "1.3"), where printf would round it to even.
        return "\(TurnFigures.fixed(v, u == 0 || v >= 100 ? 0 : 1)) \(units[u])"
    }

    /// A catalog row's action when part of it is already on the device: what is there and the
    /// whole, in the units the progress beside it uses (the web's `resumeLabel`).
    public static func resume(received: Int64, total: Int64) -> String {
        Words.t("models.resume", ["got": format(received), "total": format(total)])
    }

    public static func mib(_ mib: Double) -> String { format(mib * 1024 * 1024) }
}
