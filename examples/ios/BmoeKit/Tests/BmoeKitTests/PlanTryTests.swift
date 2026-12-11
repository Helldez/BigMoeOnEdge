import XCTest
@testable import BmoeKit

/// A value tried on the plan, and the runs the server lists: read as docs/server-api.md writes them.
final class PlanTryTests: XCTestCase {
    func testATriedValueSaysWhatItDoes() throws {
        let t = PlanTry(try JSON(parsing: #"""
            {"available": true, "summary": {"sentence": "Streams the experts from storage."}, "tried": {"cache-mb": 2048},
             "effects": [{"code": "speed", "tone": "ok", "text": "Faster: 9.1 tok/s against 8.0.", "before": 8.0, "after": 9.1},
                         {"code": "moved", "tone": "warn", "text": "The plan moved one setting to fit it.",
                          "moved": [{"knob": "n-gpu-layers", "label": "Layers on the GPU", "before": 20, "after": "12"}]}]}
            """#))
        XCTAssertEqual(t.plan.sentence, "Streams the experts from storage.")
        XCTAssertEqual(t.effects.map(\.code), ["speed", "moved"])
        XCTAssertEqual(t.effects[0].after, 9.1)
        XCTAssertEqual(t.effects[1].moved.first?.before, "20")
        XCTAssertEqual(t.effects[1].moved.first?.after, "12")
        XCTAssertEqual(t.tone, "warn")
    }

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
