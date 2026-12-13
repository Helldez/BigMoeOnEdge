import XCTest
@testable import BmoeKit

/// The runs the server lists, read as docs/server-api.md writes them.
final class RunsTests: XCTestCase {
    func testRunsAreListedWithTheirPace() throws {
        let runs = RunEntry.parse(try JSON(parsing: #"""
            {"runs": [{"model": "q.gguf", "started": 1765448100, "auto": true, "predicted_tok_s": 10, "measured_tok_s": 12,
                       "tokens": 80, "changed": [{"key": "ctx-size", "label": "Context", "value_text": "8192"}]},
                      {"model": "r.gguf", "started": 1765440000, "auto": false, "measured_tok_s": 0, "tokens": 0, "changed": []}]}
            """#))
        XCTAssertEqual(runs.map(\.model), ["q.gguf", "r.gguf"])
        XCTAssertEqual(runs[0].pace ?? 0, 1.2, accuracy: 1e-9)
        XCTAssertNil(runs[1].pace)
        XCTAssertEqual(runs[0].changed.first?.valueText, "8192")
    }
}
