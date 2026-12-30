import XCTest
@testable import BmoeKit

/// What the app keeps for itself: conversations from before the server held them, and what a download still owes.
final class StorageTests: XCTestCase {
    private var dir: URL!

    override func setUpWithError() throws {
        dir = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        try? FileManager.default.removeItem(at: dir)
    }

    func testConversationsRoundTripNewestFirst() throws {
        let store = ConversationStore(directory: dir.appendingPathComponent("c"))
        var older = Conversation(messages: [ChatMessage(role: .user, content: "first line\nsecond")], updated: Date(timeIntervalSince1970: 1))
        let newer = Conversation(messages: [ChatMessage(role: .user, content: "hello")], updated: Date(timeIntervalSince1970: 2))
        older.messages.append(ChatMessage(role: .assistant, content: "ok", reasoning: "r", metrics: "1 tok/s"))
        try store.save(older)
        try store.save(newer)
        let list = store.list()
        XCTAssertEqual(list.map(\.id), [newer.id, older.id])
        XCTAssertEqual(list[1].title, "first line")
        XCTAssertEqual(list[1].messages.last?.reasoning, "r")
        store.delete(newer.id)
        XCTAssertEqual(store.list().count, 1)
        XCTAssertEqual(Conversation().title, "New chat")
    }

    func testADownloadOwesOnlyTheFilesWithoutTheirExactSize() throws {
        try Data(count: 4).write(to: dir.appendingPathComponent("a.gguf"))
        try Data(count: 2).write(to: dir.appendingPathComponent("b.gguf"))
        let files = [CatalogFile(name: "a.gguf", bytes: 4, url: "https://x/a"), CatalogFile(name: "b.gguf", bytes: 4, url: "https://x/b"),
                     CatalogFile(name: "c.gguf", bytes: 4, url: "https://x/c")]
        XCTAssertEqual(DownloadPlan.remaining(files, in: dir).map(\.name), ["b.gguf", "c.gguf"])
    }

    func testAStoppedDownloadCountsWhatLandedAndWhatItsResumeDataHolds() throws {
        let models = dir.appendingPathComponent("models"), resume = dir.appendingPathComponent("resume")
        try FileManager.default.createDirectory(at: models, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: resume, withIntermediateDirectories: true)
        let files = [CatalogFile(name: "a.gguf", bytes: 4, url: "https://x/a"), CatalogFile(name: "b.gguf", bytes: 10, url: "https://x/b")]
        try Data(count: 4).write(to: models.appendingPathComponent("a.gguf"))
        // Nothing to resume without resume data, though a shard landed whole.
        XCTAssertNil(DownloadPlan.partial(files, in: models, resumeDir: resume))
        let data = try PropertyListSerialization.data(fromPropertyList: ["NSURLSessionResumeBytesReceived": 6,
                                                                          "NSURLSessionResumeInfoTempFileName": "CFNetworkDownload_x.tmp"],
                                                      format: .binary, options: 0)
        try data.write(to: resume.appendingPathComponent("b.gguf.resume"))
        XCTAssertEqual(ResumeData.bytesReceived(data), 6)
        XCTAssertEqual(DownloadPlan.partial(files, in: models, resumeDir: resume), 10)
        // Resume data the system no longer reads the same way still says a download can resume.
        try Data("not a plist".utf8).write(to: resume.appendingPathComponent("b.gguf.resume"))
        XCTAssertEqual(DownloadPlan.partial(files, in: models, resumeDir: resume), 4)
        // The bytes it names are found in the folders the system keeps them in.
        try Data(count: 6).write(to: dir.appendingPathComponent("CFNetworkDownload_x.tmp"))
        XCTAssertEqual(ResumeData.tempFile(data, candidates: [resume, dir])?.lastPathComponent, "CFNetworkDownload_x.tmp")
        XCTAssertNil(ResumeData.tempFile(data, candidates: [resume]))
    }

    func testTheLiveCardSplitsTheWall() throws {
        var t = Telemetry()
        t.computeThreads = 4
        t.busyThreads = 4
        t.apply(token: try JSON(parsing: #"{"step":3,"wall_ms":100,"flash_wait_ms":30,"mgmt_ms":5,"cpu_ms":200}"#))
        let b = t.breakdown
        XCTAssertFalse(b.isAverage)
        XCTAssertEqual(b.computeMs, 50)
        XCTAssertEqual(b.unattributedMs, 15)
        XCTAssertEqual(b.cpuBusyPct, 50)
        XCTAssertEqual(t.rate, 10)
        t.apply(done: try JSON(parsing: #"{"tok_s":5,"flash_wait_s_tok":0.1,"mgmt_s_tok":0.0,"cpu_s_tok":0.4,"tokens":9}"#))
        XCTAssertTrue(t.breakdown.isAverage)
        XCTAssertEqual(t.breakdown.wallMs, 200)
        XCTAssertEqual(t.breakdown.computeMs, 100)
        XCTAssertEqual(t.step, 9)
    }

    func testSpeculativeBatchesScaleRateAndCarryAlongRowsPreservePassMetrics() throws {
        var t = Telemetry()
        t.computeThreads = 4
        t.busyThreads = 4
        t.apply(token: try JSON(parsing: #"{"step":1,"wall_ms":90,"flash_wait_ms":18,"mgmt_ms":3,"cpu_ms":240,"cache_hit_pct":70,"mtp_batch":3}"#))
        XCTAssertEqual(t.mtpBatch, 3)
        XCTAssertEqual(t.rate, 1000 * 3 / 90, accuracy: 1e-9)
        t.apply(token: try JSON(parsing: #"{"step":2,"wall_ms":0,"flash_wait_ms":0,"mgmt_ms":0,"cpu_ms":0,"cache_hit_pct":75,"mtp_batch":3}"#))
        XCTAssertEqual(t.step, 2)
        XCTAssertEqual(t.cacheHitPct, 75)
        XCTAssertEqual(t.wallMs, 90)
        XCTAssertEqual(t.rate, 1000 * 3 / 90, accuracy: 1e-9)
        let b = t.breakdown
        XCTAssertEqual(b.wallMs, 30, accuracy: 1e-9)
        XCTAssertEqual(b.flashWaitMs, 6, accuracy: 1e-9)
        XCTAssertEqual(b.mgmtMs, 1, accuracy: 1e-9)
        XCTAssertEqual(b.computeMs, 20, accuracy: 1e-9)
        XCTAssertEqual(b.unattributedMs, 3, accuracy: 1e-9)
    }

    func testDraftingIsInTheSpeedAndNotInTheCpuOccupancy() throws {
        var t = Telemetry()
        t.computeThreads = 4
        t.busyThreads = 4
        t.apply(token: try JSON(parsing: #"{"step":1,"wall_ms":150,"mtp_draft_ms":60,"cpu_ms":360,"mtp_batch":3}"#))
        XCTAssertEqual(t.tokensPerSecond, 20, accuracy: 1e-9)
        XCTAssertEqual(t.breakdown.cpuBusyPct, 100, accuracy: 1e-9)
        t.apply(done: try JSON(parsing: #"{"tokens":3,"tok_s":20,"mtp_draft_s_tok":0.02,"cpu_s_tok":0.12}"#))
        XCTAssertEqual(t.breakdown.cpuBusyPct, 100, accuracy: 1e-9)
    }
}
