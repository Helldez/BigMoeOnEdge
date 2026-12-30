package io.bigmoeonedge.app

import io.bigmoeonedge.app.data.AdvisorEntry
import io.bigmoeonedge.app.data.AdvisorRow
import io.bigmoeonedge.app.data.CatalogEntry
import io.bigmoeonedge.app.data.CatalogFile
import io.bigmoeonedge.app.data.DiscoveredModel
import io.bigmoeonedge.app.data.ModelCheck
import io.bigmoeonedge.app.data.advisorRow
import io.bigmoeonedge.app.data.advisorSubline
import io.bigmoeonedge.app.data.calibratedText
import io.bigmoeonedge.app.data.fitWord
import io.bigmoeonedge.app.data.hideDominated
import io.bigmoeonedge.app.data.modelKey
import io.bigmoeonedge.app.data.modelTitle
import io.bigmoeonedge.app.data.offeredEntries
import io.bigmoeonedge.app.data.sortBalanced
import io.bigmoeonedge.app.data.suitsHere
import io.bigmoeonedge.app.data.tokSText
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/** The Models screen's "For this phone" list: the web UI's advisor rules (ui/src/lib/machine.test.ts). */
class AdvisorTest {
    private fun row(id: String, tone: String, tokS: Double?, params: Long, good: Boolean = false, bytes: Long = params / 2) =
        AdvisorRow(id, id, "", bytes, ModelCheck(true, "", tone, "", "", "", "", runsHere = tone != "err"), tokS, params, tone, good)

    @Test
    fun ordersWhatRunsFirstThenGoodHereLargestFirst() {
        val rows = listOf(row("slow-big", "ok", 3.0, 200_000_000_000), row("fast-small", "ok", 40.0, 4_000_000_000, true),
            row("mid", "ok", 15.0, 35_000_000_000, true), row("no", "err", null, 700_000_000_000))
        assertEquals(listOf("mid", "fast-small", "slow-big", "no"), sortBalanced(rows).map { it.id })
    }

    @Test
    fun ordersByTheServersGoodHereNeverAPaceOfItsOwn() {
        val g = listOf(row("quick", "ok", 50.0, 2_000_000_000), row("big", "ok", 9.0, 30_000_000_000, true), row("small", "ok", 20.0, 8_000_000_000, true))
        assertEquals(listOf("big", "small", "quick"), sortBalanced(g).map { it.id })
    }

    @Test
    fun putsTheSmallerFirstBeforeThePhoneIsMeasured() {
        val g = listOf(row("giant", "ok", null, 100_000_000_000, bytes = 60_000_000_000), row("small", "ok", null, 4_000_000_000, bytes = 3_000_000_000))
        assertEquals(listOf("small", "giant"), sortBalanced(g).map { it.id })
    }

    @Test
    fun readsTheCheck() {
        val c = ModelCheck.of(JSONObject("""{"model":{"n_params":35000000000},"verdict":{"tone":"warn"},"estimate":{"tok_s":12}}"""))
        val r = advisorRow(AdvisorEntry("x", "X", "Q4", 1), c)
        assertEquals(12.0, r.tokS!!, 0.0)
        assertEquals(35_000_000_000, r.params)
        assertEquals("warn", r.tone)
        assertEquals(false, r.good)
        assertNull(advisorRow(AdvisorEntry("x", "X", "Q4", 1), null).tokS)
    }

    @Test
    fun showsADiscoveredFamilyAsTheVariantTheServerPicked() {
        val c = ModelCheck.of(JSONObject("""{"title":"b-Q8.gguf","picked":{"id":"hf:a/b/b-Q8.gguf","name":"b-Q8.gguf","quant":"Q8_0","bytes":20},
            "model":{"n_params":1000000000},"verdict":{"tone":"ok","good_here":true}}"""))
        val r = advisorRow(AdvisorEntry("hf:a/b", "b-Q4.gguf", "Q4", 10), c)
        assertEquals(listOf("hf:a/b", "b-Q8.gguf", "Q8_0", 20L, true), listOf(r.id, r.title, r.quant, r.bytes, r.good))
        assertEquals("b-Q8.gguf", c.picked!!.name)
    }

    @Test
    fun hidesARowAnotherThatRunsHereBeatsOnSpeedSizeAndBits() {
        val d = listOf(
            row("best", "ok", 20.0, 30_000_000_000, true, 18_000_000_000),
            row("beaten", "ok", 10.0, 8_000_000_000, true, 4_000_000_000),
            row("faster", "ok", 40.0, 4_000_000_000, true, 2_000_000_000),
            row("tie", "ok", 20.0, 30_000_000_000, true, 18_000_000_000),
            row("unpriced", "ok", null, 1_000_000_000),
            row("refused", "err", 90.0, 100_000_000_000, false, 80_000_000_000),
        )
        assertEquals(listOf("best", "faster", "tie", "unpriced", "refused"), hideDominated(d).map { it.id })
    }

    @Test
    fun keepsOneRowOfAFileTwoPublishersOffer() {
        val a = row("a", "ok", 20.0, 1_000_000_000, true, 1_000_000_000).copy(title = "m-Q8_0.gguf", quant = "Q8_0")
        assertEquals(listOf("a"), hideDominated(listOf(a, a.copy(id = "b"))).map { it.id })
    }

    @Test
    fun keepsOneRowOfAModelTheCatalogAndAPublisherOfferTheOneTheOrderPutsFirst() {
        val cat = row("catalog", "ok", 12.0, 35_000_000_000, false, 20_000_000_000).copy(title = "Qwen4-35B-A3B")
        val hf = row("hf", "ok", 18.0, 35_000_000_000, true, 18_000_000_000).copy(title = "Qwen4-35B-A3B-Q8_0.gguf")
        assertEquals(listOf("hf"), hideDominated(listOf(cat, hf)).map { it.id })
    }

    @Test
    fun showsTheGoodOnesOnceTheyArePricedAndWhatRunsBefore() {
        val unchecked = row("unchecked", "", null, 0).copy(check = null)
        val priced = listOf(row("good", "ok", 20.0, 1, true), row("slow", "ok", 2.0, 1), row("no", "err", null, 1), unchecked)
        assertEquals(listOf("good", "unchecked"), suitsHere(priced).map { it.id })
        val unpriced = listOf(row("runs", "ok", null, 1), row("no", "err", null, 1), unchecked)
        assertEquals(listOf("runs", "unchecked"), suitsHere(unpriced).map { it.id })
    }

    @Test
    fun namesAModelAsPeopleDo() {
        assertEquals("Qwen3 30B A3B", modelTitle("Qwen3-30B-A3B-Q4_K_M.gguf"))
        assertEquals("Qwen3 30B A3B", modelTitle("Qwen3-30B-A3B-UD-Q4_K_XL-00001-of-00003.gguf"))
        assertEquals(modelKey("Qwen4-35B-A3B"), modelKey("Qwen4-35B-A3B-Q8_0.gguf"))
    }

    @Test
    fun offersTheCatalogThenWhatWasFoundThatItDoesNotList() {
        val e = CatalogEntry("a-q4", "A", "Q4_K_M", "", 10, "available", listOf(CatalogFile("a.gguf", 10, "https://x/a.gguf")))
        val found = DiscoveredModel.list(JSONObject("""{"models":[
            {"id":"hf:p/a","title":"a-Q8_0","variants":[{"id":"a-q4"}]},
            {"id":"hf:p/b","title":"b-Q8_0","quant":"Q8_0","bytes":7,"repo":"p/b","revision":"abc","name":"b-Q8_0.gguf"}]}"""))
        assertEquals(listOf("a-q4", "hf:p/b"), offeredEntries(listOf(e), found).map { it.id })
        assertEquals("abc", found[1].revision)
    }

    @Test
    fun saysTheRowAndThePanelInTheServersFigures() {
        val r = row("r", "ok", 12.34, 1_000_000_000, bytes = 600_000_000).copy(quant = "Q4_K_M")
        assertEquals("Q4_K_M · 4.8 bits · 572 MiB", advisorSubline(r))
        assertEquals("572 MiB", advisorSubline(r.copy(quant = "", params = 0)))
        assertEquals("12.3 tok/s", tokSText(12.34))
        val c = ModelCheck(true, "", "ok", "", "", "", "", fit = "fits", bytes = 10, budget = 4)
        assertEquals("Part from storage", fitWord(c))
        assertEquals("Fits in memory", fitWord(c.copy(budget = 20)))
        assertEquals("Too large", fitWord(c.copy(fit = "will_not_fit")))
        assertEquals("Memory unknown", fitWord(c.copy(budget = 0)))
        assertNull(calibratedText(c))
        assertEquals(
            "Set by this phone's own answers: they ran at 80% of the speed this list priced them at, so the plan's 15.0 tok/s is scaled to match.",
            calibratedText(c.copy(calibration = 0.8, plannedTokS = 15.0)),
        )
    }
}
