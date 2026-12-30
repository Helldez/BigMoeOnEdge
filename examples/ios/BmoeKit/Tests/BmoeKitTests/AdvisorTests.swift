import XCTest
@testable import BmoeKit

/// "For this phone": the web UI's advisor rules (ui/src/lib/machine.test.ts), the same cases, so the
/// phone orders and leaves out the server's answers as the computer does.
final class AdvisorTests: XCTestCase {
    private func check(_ json: String) throws -> ModelCheck { ModelCheck(try JSON(parsing: json)) }

    /// A checked row: tone, price (nil: not priced), parameters, good here, bytes (half the parameters).
    private func row(_ id: String, _ tone: String, _ tokS: Double?, _ params: Double, good: Bool = false,
                     bytes: Int64? = nil, title: String? = nil, quant: String = "") throws -> Advisor.Row
    {
        let est = tokS.map { #","estimate":{"tok_s":\#($0)}"# } ?? ""
        let c = try check(#"{"model":{"n_params":\#(params)},"verdict":{"tone":"\#(tone)","runs_here":\#(tone != "err"),"good_here":\#(good)}\#(est)}"#)
        return Advisor.Row(id: id, title: title ?? id, quant: quant, bytes: bytes ?? Int64(params / 2), check: c)
    }

    private func ids(_ rows: [Advisor.Row]) -> [String] { rows.map(\.id) }

    func testWhatRunsComesFirstThenTheGoodOnesLargestFirst() throws {
        let rows = [try row("slow-big", "ok", 3, 200e9), try row("fast-small", "ok", 40, 4e9, good: true),
                    try row("mid", "ok", 15, 35e9, good: true), try row("no", "err", nil, 700e9)]
        XCTAssertEqual(ids(Advisor.sorted(rows)), ["mid", "fast-small", "slow-big", "no"])
    }

    func testTheCheckIsRead() throws {
        let c = try check(#"{"model":{"n_params":35e9},"verdict":{"tone":"warn"},"estimate":{"tok_s":12}}"#)
        let r = Advisor.Row(id: "x", title: "X", quant: "Q4", bytes: 1, check: c)
        XCTAssertEqual(r.tokS, 12)
        XCTAssertEqual(r.params, 35e9)
        XCTAssertEqual(r.tone, "warn")
        XCTAssertFalse(r.good)
    }

    func testTheServersGoodHereOrdersNeverAPaceOfItsOwn() throws {
        // 'quick' is fast but the server did not call it good here: it falls behind the good ones.
        let g = [try row("quick", "ok", 50, 2e9), try row("big", "ok", 9, 30e9, good: true),
                 try row("small", "ok", 20, 8e9, good: true)]
        XCTAssertEqual(ids(Advisor.sorted(g)), ["big", "small", "quick"])
    }

    func testADiscoveredFamilyIsTheVariantTheServerPicked() throws {
        let c = try check(#"{"title":"b-Q8.gguf","picked":{"id":"hf:a/b/b-Q8.gguf","name":"b-Q8.gguf","quant":"Q8_0","bytes":20},"model":{"n_params":1e9},"verdict":{"tone":"ok","good_here":true}}"#)
        let r = Advisor.Row(id: "hf:a/b", title: "b-Q4.gguf", quant: "Q4", bytes: 10, check: c)
        XCTAssertEqual(r.id, "hf:a/b")
        XCTAssertEqual(r.title, "b-Q8.gguf")
        XCTAssertEqual(r.quant, "Q8_0")
        XCTAssertEqual(r.bytes, 20)
        XCTAssertTrue(r.good)
        let f = Advisor.Found(id: "hf:a/b", title: "b-Q4", quant: "Q4", bytes: 10, repo: "a/b", revision: "abc", name: "b-Q4.gguf")
        XCTAssertEqual(f.addRequest(c).repo, "a/b/tree/abc")
        XCTAssertEqual(f.addRequest(c).name, "b-Q8.gguf")
        // Before the check answers, the variant shown.
        XCTAssertEqual(f.addRequest(nil).name, "b-Q4.gguf")
    }

    func testARowAnotherThatRunsBeatsOnSpeedSizeAndBitsIsHidden() throws {
        let d = [
            try row("best", "ok", 20, 30e9, good: true, bytes: 18_000_000_000),
            try row("beaten", "ok", 10, 8e9, good: true, bytes: 4_000_000_000),
            try row("faster", "ok", 40, 4e9, good: true, bytes: 2_000_000_000),
            try row("tie", "ok", 20, 30e9, good: true, bytes: 18_000_000_000),
            try row("unpriced", "ok", nil, 1e9),
            try row("refused", "err", 90, 100e9, bytes: 80_000_000_000),
        ]
        XCTAssertEqual(ids(Advisor.hideDominated(d)), ["best", "faster", "tie", "unpriced", "refused"])
    }

    func testOneRowOfAFileTwoPublishersOffer() throws {
        let a = try row("a", "ok", 20, 1e9, good: true, bytes: 1_000_000_000, title: "m-Q8_0.gguf", quant: "Q8_0")
        let b = Advisor.Row(id: "b", title: a.title, quant: a.quant, bytes: a.bytes, check: a.check)
        XCTAssertEqual(ids(Advisor.hideDominated([a, b])), ["a"])
    }

    func testOneRowOfAModelTheCatalogAndAPublisherOfferTheOneTheOrderPutsFirst() throws {
        let cat = try row("catalog", "ok", 12, 35e9, bytes: 20_000_000_000, title: "Qwen4-35B-A3B")
        let hf = try row("hf", "ok", 18, 35e9, good: true, bytes: 18_000_000_000, title: "Qwen4-35B-A3B-Q8_0.gguf")
        XCTAssertEqual(ids(Advisor.hideDominated([cat, hf])), ["hf"])
    }

    func testTheSmallerFirstBeforeTheDeviceIsMeasured() throws {
        let g = [try row("giant", "ok", nil, 100e9, bytes: 60_000_000_000), try row("small", "ok", nil, 4e9, bytes: 3_000_000_000)]
        XCTAssertEqual(ids(Advisor.sorted(g)), ["small", "giant"])
    }

    func testTheGoodOnesShownTheRestBehindShowMore() throws {
        let unchecked = Advisor.Row(id: "asking", title: "asking", quant: "", bytes: 1, check: nil)
        let rows = [try row("good", "ok", 20, 8e9, good: true), try row("slow", "ok", 2, 9e9), try row("no", "err", nil, 700e9), unchecked]
        let l = Advisor.list(rows)
        XCTAssertEqual(ids(l.all), ["good", "slow", "asking", "no"])
        // A row not checked yet stays, so the list fills in as the answers come.
        XCTAssertEqual(ids(l.good), ["good", "asking"])
        // Before any price, what runs here is shown.
        let unpriced = [try row("fits", "ok", nil, 8e9), try row("no", "err", nil, 700e9)]
        XCTAssertEqual(ids(Advisor.suits(unpriced)), ["fits"])
    }

    func testWhatARowSays() throws {
        let r = try row("m", "ok", 12.34, 30e9, good: true, bytes: 18_000_000_000, title: "Qwen3-30B-A3B-Q4_K_M.gguf", quant: "Q4_K_M")
        XCTAssertEqual(r.name, "Qwen3 30B A3B")
        XCTAssertEqual(r.detail, "Q4_K_M · 4.8 bits · 16.8 GiB")
        XCTAssertEqual(r.speedText, "12.3 tok/s")
        XCTAssertEqual(try row("u", "ok", nil, 0).speedText, "After a first load")
        XCTAssertNil(Advisor.Row(id: "p", title: "p", quant: "", bytes: 1, check: nil).speedText)
    }

    func testTheDetailSaysHowThePriceWasSet() throws {
        let c = try check(#"{"model":{"size_text":"35B parameters"},"verdict":{},"estimate":{"tok_s":9,"planned_tok_s":12,"calibration":0.75,"kept":true,"scope_text":"The processor's price."}}"#)
        XCTAssertEqual(Advisor.notes(c), [
            "35B parameters", "The processor's price.",
            "Set by this phone's own answers: they ran at 75% of the speed this list priced them at, so the plan's 12.0 tok/s is scaled to match.",
            "From the last time this phone was measured: loading a model measures it again.",
        ])
        XCTAssertEqual(Advisor.notes(try check(#"{"verdict":{}}"#)), [])
    }

    func testDiscoveredFamiliesTheCatalogHoldsAreNotOffered() throws {
        let found = Advisor.Found.parse(try JSON(parsing: #"{"models":[{"id":"hf:a/x","title":"x","repo":"a/x","revision":"r","name":"x.gguf","variants":[{"id":"hf:a/x/x-Q8.gguf"}]},{"id":"hf:a/y","title":"y"}]}"#))
        let entry = CatalogEntry(try JSON(parsing: #"{"id":"hf:a/x/x-Q8.gguf","files":[{"name":"x-Q8.gguf","bytes":1,"url":"https://h/x"}]}"#))!
        XCTAssertEqual(Advisor.Found.notIn([entry], found).map(\.id), ["hf:a/y"])
    }

    func testAModelsNameFromItsFile() {
        XCTAssertEqual(ModelName.title("Qwen3-30B-A3B-Q4_K_M.gguf"), "Qwen3 30B A3B")
        XCTAssertEqual(ModelName.title("Example-MoE-30B-UD-Q4_K_XL.gguf"), "Example MoE 30B")
        XCTAssertEqual(ModelName.title("gpt-oss-120b-MXFP4.gguf"), "gpt oss 120b")
        XCTAssertEqual(ModelName.title("Model-IQ2_XXS"), "Model")
        XCTAssertEqual(ModelName.title("Model-BF16-00001-of-00003.gguf"), "Model")
        XCTAssertEqual(ModelName.title("/models/OLMoE-1B-7B.gguf"), "OLMoE 1B 7B")
        XCTAssertNotEqual(ModelName.title("Q4_K_M"), "")
        XCTAssertEqual(ModelName.key("Qwen4-35B-A3B"), ModelName.key("Qwen4-35B-A3B-Q8_0.gguf"))
    }
}
