import XCTest
@testable import BmoeKit

/// The cases every UI reads (ui/src/lib/parity.json): a size and a split of a token's time are
/// written the same on the web, Android and here.
final class ParityTests: XCTestCase {
    private func parity() throws -> JSON {
        // Tests/BmoeKitTests → examples/ios/BmoeKit → the repository's root.
        let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().appendingPathComponent("../../../../..")
        return try JSON(parsing: Data(contentsOf: root.appendingPathComponent("ui/src/lib/parity.json").standardizedFileURL))
    }

    func testSizesAreWrittenAsTheWebWritesThem() throws {
        let cases = try parity()["bytes"].array ?? []
        XCTAssertFalse(cases.isEmpty)
        for c in cases {
            let pair = c.array ?? []
            XCTAssertEqual(ByteText.format(pair[0].double(or: -1)), pair[1].string(or: ""), "\(pair[0])")
        }
        // A test model never reads as "0.0" of a larger unit (#359).
        XCTAssertEqual(ByteText.format(Int64(7_340_032)), "7.0 MiB")
        XCTAssertEqual(ByteText.mib(1536), "1.5 GiB")
    }

    func testATokensTimeSplitsAsTheWebSplitsIt() throws {
        let cases = try parity()["split"].array ?? []
        XCTAssertFalse(cases.isEmpty)
        for c in cases {
            let parts = (c["parts"].array ?? []).map { $0.double(or: 0) }
            let pct = (c["pct"].array ?? []).map { $0.int(or: -1) }
            XCTAssertEqual(TurnFigures.wholeShares(parts), pct, "\(parts)")
        }
    }

    func testTokenRateMatchesSharedParityCases() throws {
        let cases = try parity()["token_rate"].array ?? []
        XCTAssertFalse(cases.isEmpty)
        for c in cases {
            var t = Telemetry()
            t.apply(token: c)
            XCTAssertEqual(t.tokensPerSecond, c["tok_s"].double(or: -1), accuracy: 1e-6, "\(c)")
        }
    }
}
