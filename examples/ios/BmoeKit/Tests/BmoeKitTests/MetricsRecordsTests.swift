import XCTest
@testable import BmoeKit

/// The records the server writes, read back: the list, the file, and the arithmetic of the views.
final class MetricsRecordsTests: XCTestCase {
    func testTheListIsTheServersNewestFirst() throws {
        let r = MetricsRecords(try JSON(parsing: #"""
            {"recording":true,"records":[{"name":"bmoe-20261211-101500.csv","bytes":2048,"modified":1765448100,"current":true},
             {"name":"bmoe-20261210-090000.csv","bytes":10,"modified":1765357200}]}
            """#))
        XCTAssertTrue(r.recording)
        XCTAssertEqual(r.records.map(\.name), ["bmoe-20261211-101500.csv", "bmoe-20261210-090000.csv"])
        XCTAssertEqual(r.records.map(\.current), [true, false])
        XCTAssertEqual(r.records[0].bytes, 2048)
        XCTAssertEqual(APIClient.escape(record: "a b.csv"), "a%20b.csv")
    }

    func testAServerRecordReadsByName() {
        let text = """
            # bmoe_metrics v=server engine=0.56.0 model=q.gguf arch=qwen3moe n_ctx=4096 n_expert_used=8 streaming=1 compute_threads=4 busy_threads=6
            # cache_mb=auto overlap=1
            step,steps,wall_ms,io_ms,compute_ms,mgmt_ms,stall_ms,flash_wait_ms,read_mib,cache_hit_pct,cache_budget_mib,rss_mib,mem_available_mib,majflt,cpu_ms,dense_resident_frac,mtp_batch,cpu_temp_c,turn
            1,8,250.5,1,2,3,0,10,4,-1,512,900,2000,0,800,-1,1,,0
            2,8,200,1,2,3,0,20,4,40,512,900,2000,0,700,0.9,1,51.5,0
            3,8,100,1,2,3,0,30,4,60,512,900,2000,0,600,0.9,1,52,0
            # summary turn=0 tokens=3 tok/s=4.500 prefill_s=0.2 n_prompt=9 n_past=12 cache_hit_pct=60.0 read_mib=12 majflt_tok=0 cpu_s_tok=0.7
            """
        let f = MetricsFile(text: text)
        XCTAssertEqual(f.info["model"], "q.gguf")
        XCTAssertEqual(f.info["v"], "server")
        XCTAssertEqual(f.info["cache_mb"], "auto")
        XCTAssertEqual(f.column("wall_ms"), [250.5, 200, 100])
        XCTAssertEqual(f.column("cache_hit_pct"), [nil, 40, 60])
        XCTAssertEqual(f.column("cpu_temp_c"), [nil, 51.5, 52])
        XCTAssertTrue(f.plottable.contains("cpu_temp_c"))
        XCTAssertFalse(f.plottable.contains("turn"))
        XCTAssertEqual(f.title, "q.gguf, 4.50 tok/s")
        XCTAssertEqual(ColumnStats(f.column("wall_ms")!)?.mean ?? 0, 183.5, accuracy: 1e-9)
        // Two columns of it: the faster the token, the more of it waited on the disk.
        let r = MetricsMath.pearson(f.column("wall_ms")!, f.column("flash_wait_ms")!)!
        XCTAssertLessThan(r, -0.9)
        XCTAssertEqual(MetricsMath.strengthKey(r), "metrics.records.r.opposite")
        // A copy with another setting: the same columns, one key differs.
        let g = MetricsFile(text: text.replacingOccurrences(of: "overlap=1", with: "overlap=0"))
        XCTAssertEqual(MetricsMath.shared(f, g), f.plottable)
        XCTAssertEqual(MetricsMath.differing(f, g), ["overlap"])
    }

    func testCorrelationNeedsThreePairsAndMovement() {
        XCTAssertNil(MetricsMath.pearson([1, 2], [1, 2]))
        XCTAssertNil(MetricsMath.pearson([1, 1, 1], [1, 2, 3]))
        XCTAssertEqual(MetricsMath.pearson([1, nil, 2, 3], [2, 9, 4, 6]) ?? 0, 1, accuracy: 1e-12)
        XCTAssertEqual(MetricsMath.strengthKey(0.1), "metrics.records.r.none")
        XCTAssertEqual(MetricsMath.normalized([2, nil, 4, 3]), [0, nil, 1, 0.5])
        XCTAssertEqual(MetricsMath.normalized([5, 5]), [0.5, 0.5])
    }

    func testAColumnIsNamedInPlainWords() {
        XCTAssertEqual(MetricColumn.label("wall_ms"), "Token time")
        XCTAssertNotNil(MetricColumn.help("cpu_temp_c"))
        XCTAssertEqual(MetricColumn.label("new_column"), "new_column")
        XCTAssertNil(MetricColumn.help("new_column"))
    }
}
