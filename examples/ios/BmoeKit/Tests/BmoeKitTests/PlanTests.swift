import XCTest
@testable import BmoeKit

/// The plan as the Plan screen draws it: every word from the server, a code only beside a word.
final class PlanTests: XCTestCase {
    /// The sample of docs/server-api.md, `GET /api/plan`.
    static let sample = #"""
        {"available": true, "model": "C:/models/Qwen3.6-35B-A3B-Q4_K_M.gguf",
         "machine": "16 cores, 3388 MiB available of 15182 MiB, 33 GiB/s on this model's matmul",
         "regime": "experts-stream", "streaming_declined": false, "decline_reason": "",
         "decisions": [{"knob": "cache-mb", "label": "Expert cache", "group": "set", "value": "703",
                        "source": "derived", "brief": "703 MiB: what the cache earns most with, after the dense weights.",
                        "reason": "..."}],
         "values": {"cache-mb": 703, "threads": 8}, "args": ["--moe-stream", "--cache-mb", "703"],
         "not_applicable": [],
         "summary": {"sentence": "Experts stream from flash, with a 0.7 GiB cache.",
                     "lanes": [{"phase": "prompt", "label": "Prompt", "on": ["CPU"]},
                               {"phase": "tokens", "label": "Tokens", "on": ["CPU"]}]},
         "predicted": {"s_per_token": 0.302, "cache_hit_pct": 38.0},
         "memory": {"pools": [{"name": "host", "label": "This process", "cap_bytes": 3552575488,
                               "lockable_cap_bytes": 0, "held_bytes": 3322400768, "locked_bytes": 0,
                               "rows": [{"name": "dense", "label": "Dense", "bytes": 1932735283,
                                         "locked": false, "in_turn": false}]}]},
         "devices": [{"name": "CPU", "description": "...", "cpu": true, "own_memory": false, "memory_total": 0,
                      "prompt_ratio": 1.0, "token_ratio": 1.0, "rate_text": "The reference",
                      "uses": ["prompt", "tokens"], "status": "used", "badge": "Prompt and tokens",
                      "why": "The host: every rate is measured against it."}],
         "devices_none": "build", "devices_none_text": "No other device: this build carries no backend for one.",
         "explain": "..."}
        """#

    /// A measurement stopped on request is read as cancelled, never as a plan to draw.
    func testAStoppedMeasurementIsCancelledNotAPlan() throws {
        let stopped = PlanResult(try JSON(parsing: #"{"available":true,"cancelled":true,"declined":true,"decline_reason":"the measurement was stopped"}"#))
        XCTAssertTrue(stopped.available && stopped.cancelled)
        XCTAssertFalse(PlanResult(try JSON(parsing: #"{"available":true,"decisions":[]}"#)).cancelled)
        XCTAssertEqual(StatusWords.stopped(.load), "The load was stopped. Load a model again from Models when you want one.")
    }

    func testTheDocumentedPlanReadsWhole() throws {
        let p = PlanResult(try JSON(parsing: Self.sample))
        XCTAssertTrue(p.available)
        XCTAssertEqual(p.model, "C:/models/Qwen3.6-35B-A3B-Q4_K_M.gguf")
        XCTAssertFalse(p.none)
        XCTAssertFalse(p.cached)
        XCTAssertEqual(p.sentence, "Experts stream from flash, with a 0.7 GiB cache.")
        XCTAssertEqual(p.lanes.map(\.label), ["Prompt", "Tokens"])
        XCTAssertEqual(p.lanes[1].on, ["CPU"])
        XCTAssertEqual(p.predicted?.sPerToken, 0.302)
        XCTAssertEqual(p.predicted?.cacheHitPct, 38)
        XCTAssertNil(p.measured)
        XCTAssertEqual(p.pools.count, 1)
        XCTAssertEqual(p.pools[0].label, "This process")
        XCTAssertEqual(p.pools[0].capBytes, 3_552_575_488)
        XCTAssertEqual(p.pools[0].rows, [.init(name: "dense", label: "Dense", bytes: 1_932_735_283, locked: false, inTurn: false)])
        XCTAssertEqual(p.devices.first?.badge, "Prompt and tokens")
        XCTAssertEqual(p.devices.first?.status, "used")
        XCTAssertEqual(p.devices.first?.uses, ["prompt", "tokens"])
        XCTAssertEqual(p.devices.first?.rateText, "The reference")
        XCTAssertEqual(p.devicesNoneText, "No other device: this build carries no backend for one.")
        let d = try XCTUnwrap(p.decisions.first)
        XCTAssertEqual(d.title, "Expert cache")
        XCTAssertEqual(d.group, "set")
        XCTAssertTrue(d.brief.hasPrefix("703 MiB"))
        XCTAssertEqual(d.shownValue, "703")
        let speed = p.decodeRates
        XCTAssertEqual(try XCTUnwrap(speed.expected), 1 / 0.302, accuracy: 1e-9)
        XCTAssertNil(speed.measured)
        XCTAssertNil(p.speedCheck)
    }

    func testMeasuredTurnSetsBesideThePrediction() throws {
        let p = PlanResult(try JSON(parsing: #"""
            {"available":true,"from_last_load":true,"predicted":{"s_per_token":0.2},
             "measured":{"s_per_token":0.16,"cache_hit_pct":-1,"tokens":64},
             "speed_check":{"badge":"+25%","against":"against the 5.0 expected","tone":"ok"}}
            """#))
        XCTAssertTrue(p.fromLastLoad)
        XCTAssertEqual(p.measured?.tokens, 64)
        XCTAssertEqual(p.predicted?.cacheHitPct, -1)
        let c = try XCTUnwrap(p.speedCheck)
        XCTAssertEqual(c.badge, "+25%")
        XCTAssertEqual(c.against, "against the 5.0 expected")
        XCTAssertTrue(c.ok)
    }

    func testFarApartIsTheServersRatioNeverAPercentage() throws {
        // A phone measured 1.7 tok/s against ~0.02 predicted: the server says "84x", and the app
        // shows that as sent rather than "+8314%".
        let p = PlanResult(try JSON(parsing: #"{"available":true,"from_last_load":true,"predicted":{"s_per_token":49.5},"measured":{"s_per_token":0.588,"cache_hit_pct":-1,"tokens":70},"speed_check":{"badge":"84x","against":"the 0.020 expected","tone":"ok"}}"#))
        XCTAssertEqual(p.figures.speedCheck?.badge, "84x")
        XCTAssertEqual(p.figures.speedCheck?.against, "the 0.020 expected")
        let slow = PlanResult(try JSON(parsing: #"{"available":true,"speed_check":{"badge":"0.31x","against":"the 4.0 expected","tone":"warn"}}"#))
        XCTAssertEqual(slow.speedCheck?.ok, false)
        // Without the server's words there is no comparison, whatever the numbers say.
        let bare = PlanResult(try JSON(parsing: #"{"available":true,"predicted":{"s_per_token":49.5},"measured":{"s_per_token":0.588}}"#))
        XCTAssertNil(bare.figures.speedCheck)
    }

    func testNothingHeldIsNone() throws {
        let p = PlanResult(try JSON(parsing: #"{"available":true,"none":true}"#))
        XCTAssertTrue(p.available)
        XCTAssertTrue(p.none)
        XCTAssertTrue(p.error.isEmpty)
        XCTAssertTrue(p.decisions.isEmpty && p.pools.isEmpty && p.devices.isEmpty)
        XCTAssertNil(p.predicted)
        XCTAssertTrue(PlanResult(try JSON(parsing: #"{"available":true,"cached":true}"#)).cached)
    }

    func testDecisionsGroupAndFallBack() throws {
        let all = PlanDecision.list(try JSON(parsing: #"""
            [{"knob":"cache-mb","group":"set","value":703,"value_text":"703 MiB"},
             {"knob":"threads","group":"kept","value":8},
             {"knob":"regime","label":"Streaming mode","group":"notes","value":"-"},
             {"knob":"old","value":"1"}]
            """#))
        let g = PlanDecision.grouped(all)
        XCTAssertEqual(g.set.map(\.knob), ["cache-mb", "old"])
        XCTAssertEqual(g.kept.map(\.knob), ["threads"])
        XCTAssertEqual(g.notes.map(\.title), ["Streaming mode"])
        XCTAssertEqual(all[0].shownValue, "703 MiB")
        XCTAssertEqual(all[1].title, "threads")
        XCTAssertEqual(all[2].shownValue, "")
    }

    func testProgressEventsAndTheirEnd() throws {
        let p = try XCTUnwrap(PlanProgress(try JSON(parsing: #"{"step":"storage","label":"Storage speed","index":3,"count":7}"#)))
        XCTAssertEqual(p.label, "Storage speed")
        XCTAssertEqual(p.left, 3)
        XCTAssertEqual(p.fraction, 3.0 / 7.0, accuracy: 1e-9)
        XCTAssertEqual(PlanProgress(try JSON(parsing: #"{"step":"model","index":1,"count":7}"#))?.label, "model")
        XCTAssertNil(PlanProgress(try JSON(parsing: #"{"step":"done"}"#)))
        XCTAssertNil(PlanProgress(try JSON(parsing: #"{}"#)))
    }

    func testTheMachinesPartsCarryTheirPicturesTheStorageRateAndTheModelsSize() throws {
        let p = PlanResult(try JSON(parsing: #"""
            {"available": true, "model_facts": {"file_bytes": 9234567890, "arch": "qwen3moe", "is_moe": true,
             "n_expert": 128, "n_expert_used": 8, "n_layer": 48, "n_moe_layer": 48, "dense_bytes": 900, "resident_bytes": 700,
             "expert_bytes": 8000, "token_cycle_bytes": 500},
             "host": {"memory_total": 12000000000, "storage_mibs": 3719.0,
                      "memory_picture": {"src": "devices/memory.svg", "alt": "A memory module"},
                      "storage_picture": {"src": "devices/storage.svg", "alt": "An M.2 drive"}},
             "devices": [{"name": "HTP0", "description": "Hexagon", "kind": "card", "backend": "HTP", "status": "used",
                          "picture": {"src": "devices/npu.svg", "alt": "A neural processing unit"}},
                         {"name": "CPU", "kind": "cpu", "status": "unused"}]}
            """#))
        XCTAssertEqual(p.modelFileBytes, 9_234_567_890)
        XCTAssertEqual(p.modelFacts?.rows { "\($0)" }.map(\.value),
                       ["qwen3moe", "128, 8 per token", "48 (48 with experts)", "700", "8000, 500 a token", "9234567890"])
        XCTAssertEqual(p.host?.memoryPicture?.name, "memory")
        XCTAssertEqual(p.host?.storagePicture?.name, "storage")
        XCTAssertEqual(p.figures.storageGbs ?? 0, 3.9, accuracy: 0.05)
        XCTAssertEqual(p.devices[0].picture?.name, "npu")
        XCTAssertEqual(p.devices[0].picture?.alt, "A neural processing unit")
        XCTAssertEqual(p.devices[0].kind, "card")
        XCTAssertNil(p.devices[1].picture)
        // A server without the machine's facts: no rate, no pictures, no size.
        let bare = PlanResult(try JSON(parsing: #"{"available": true, "host": {"storage_mibs": 0}}"#))
        XCTAssertNil(bare.figures.storageGbs)
        XCTAssertNil(bare.host?.storagePicture)
        XCTAssertEqual(bare.modelFileBytes, 0)
        XCTAssertNil(bare.modelFacts)
        XCTAssertNil(PlanResult(try JSON(parsing: #"{"available": true}"#)).host)
    }
}
