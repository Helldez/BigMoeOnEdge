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

    func testARunCarriesWhatLoadingItAgainTakes() throws {
        let runs = RunEntry.parse(try JSON(parsing: #"""
            {"runs": [{"id": "7", "model": "a.gguf", "started": 2, "current": true, "loadable": true, "measured_tok_s": 0, "changed": []},
                      {"id": "6", "model": "b.gguf", "started": 1, "loadable": false, "measured_tok_s": 0, "changed": []},
                      {"model": "old.gguf", "started": 0, "measured_tok_s": 0, "changed": []}]}
            """#))
        XCTAssertEqual(runs.map(\.runID), ["7", "6", ""])
        XCTAssertEqual(runs[0].id, "7")
        XCTAssertTrue(runs[0].current && runs[0].loadable)
        XCTAssertFalse(runs[1].current || runs[1].loadable)
        XCTAssertFalse(runs[2].loadable)
    }

    func testALoadThatDidNotOpenTheModelIsSaid() throws {
        let failed = ServerInfo(try JSON(parsing: #"""
            {"version": "x", "state": "empty", "generating": false,
             "last_load": {"model": "Example-MoE-35B-A3B-Q4_K_M.gguf", "outcome": "failed", "message": "out of memory", "at": 1}}
            """#)).lastLoad
        XCTAssertEqual(failed?.text, "Example MoE 35B A3B did not load: out of memory")
        let ended = ServerInfo(try JSON(parsing: #"""
            {"version": "x", "state": "empty", "generating": false, "last_load": {"model": "m.gguf", "outcome": "ended_engine", "message": "", "at": 1}}
            """#)).lastLoad
        XCTAssertTrue(ended?.endedEngine == true && ended?.text.contains("The engine stopped while") == true)
        XCTAssertNil(ServerInfo(try JSON(parsing: #"{"version": "x", "state": "empty", "generating": false, "last_load": null}"#)).lastLoad)
    }
}
