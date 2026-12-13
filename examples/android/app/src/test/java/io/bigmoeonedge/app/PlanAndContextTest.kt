package io.bigmoeonedge.app

import io.bigmoeonedge.app.engine.ModelInfo
import io.bigmoeonedge.app.engine.ParamSpec
import io.bigmoeonedge.app.engine.PlanResult
import io.bigmoeonedge.app.engine.appliedChanges
import io.bigmoeonedge.app.engine.contextWarning
import io.bigmoeonedge.app.engine.diagnosticText
import io.bigmoeonedge.app.engine.planFigures
import io.bigmoeonedge.app.engine.rateText
import io.bigmoeonedge.app.engine.SpeedCheck
import io.bigmoeonedge.app.engine.planModelName
import io.bigmoeonedge.app.engine.ConfigState
import io.bigmoeonedge.app.engine.text
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** The Plan screen's four figures and what Apply changed, and the context warning, from the server's words. */
class PlanAndContextTest {
    private val table = ParamSpec.parse(
        JSONArray(
            """[
              {"key":"cache","label":"Expert cache","type":"int","group":"c","group_label":"C","level":"basic","unit":"MiB","default":"auto"},
              {"key":"mode","label":"Dense weights","type":"choice","group":"d","group_label":"D","level":"basic",
               "choices":[{"value":"anon","label":"held in memory"},{"value":"mmap","label":"read from the file"}],"default":"anon"},
              {"key":"lanes","label":"Read lanes","type":"int","group":"s","group_label":"S","level":"advanced","special":[{"value":0,"label":"off"}],"default":4},
              {"key":"ctx","label":"Context","type":"int","group":"g","group_label":"G","level":"basic","default":4096}
            ]""",
        ),
    )

    @Test
    fun theThreeFiguresComeFromThePredictionTheMeasurementAndTheHostPool() {
        val p = PlanResult.of(
            JSONObject(
                """{"available":true,"predicted":{"s_per_token":0.5,"cache_hit_pct":40.0,"s_per_token_worst":2.0},
                    "measured":{"s_per_token":0.4,"cache_hit_pct":45.0,"tokens":20},
                    "speed_check":{"badge":"+25%","against":"against the 2.0 expected","tone":"ok"},
                    "memory":{"pools":[{"name":"gpu","cap_bytes":10,"held_bytes":1,"rows":[]},
                                       {"name":"host","label":"This process","cap_bytes":1000,"held_bytes":600,"rows":[]}]}}""",
            ),
        )
        val f = planFigures(p)
        assertEquals(2.0, f.predictedTokS!!, 1e-9)
        assertEquals(2.5, f.measuredTokS!!, 1e-9)
        assertEquals(SpeedCheck("+25%", "against the 2.0 expected", true), f.speedCheck)
        assertEquals(40.0, f.creditedHitPct!!, 1e-9)
        assertEquals(45.0, f.measuredHitPct!!, 1e-9)
        assertEquals(600L, f.heldBytes)
        assertEquals(1000L, f.capBytes)

        val bare = planFigures(PlanResult.of(JSONObject("""{"available":true,"measured":{"s_per_token":0.4,"cache_hit_pct":-1}}""")))
        assertNull(bare.predictedTokS)
        assertNull(bare.speedCheck)
        assertNull(bare.measuredHitPct)
        assertNull(bare.capBytes)
    }

    @Test
    fun theMachinesPartsCarryTheirPicturesTheStorageRateAndTheModelsSize() {
        val p = PlanResult.of(
            JSONObject(
                """{"available":true,"model_facts":{"file_bytes":9234567890,"arch":"qwen3moe","is_moe":true,"n_expert":128,
                    "n_expert_used":8,"n_layer":48,"n_moe_layer":48,"dense_bytes":900,"resident_bytes":700,"expert_bytes":8000,
                    "token_cycle_bytes":500},
                    "host":{"memory_total":12000000000,"storage_mibs":3719.0,
                            "memory_picture":{"src":"devices/memory.svg","alt":"A memory module"},
                            "storage_picture":{"src":"devices/storage.svg","alt":"An M.2 drive"}},
                    "devices":[{"name":"HTP0","description":"Hexagon","kind":"card","backend":"HTP","status":"used",
                                "picture":{"src":"devices/npu.svg","alt":"A neural processing unit"}},
                               {"name":"CPU","kind":"cpu","status":"unused"}]}""",
            ),
        )
        assertEquals(9234567890L, p.modelFileBytes)
        assertEquals(
            listOf("Architecture" to "qwen3moe", "Experts" to "128, 8 per token", "Layers" to "48 (48 with experts)",
                "Resident" to "700", "Experts on flash" to "8000, 500 a token", "On disk" to "9234567890"),
            p.modelFacts!!.rows { it.toString() },
        )
        assertEquals("memory", p.host!!.memoryPicture!!.name)
        assertEquals("storage", p.host.storagePicture!!.name)
        assertEquals(3.9, planFigures(p).storageGbs!!, 0.05)
        assertEquals("npu", p.devices[0].picture!!.name)
        assertEquals("A neural processing unit", p.devices[0].picture!!.alt)
        assertEquals("card", p.devices[0].kind)
        assertNull(p.devices[1].picture)
        // A server without the machine's facts: no rate, no pictures, no size.
        val bare = PlanResult.of(JSONObject("""{"available":true,"host":{"storage_mibs":0}}"""))
        assertNull(planFigures(bare).storageGbs)
        assertNull(bare.host!!.storagePicture)
        assertEquals(0L, bare.modelFileBytes)
        assertNull(bare.modelFacts)
    }

    @Test
    fun thePlanSaysWhichModelItIsForByItsFileName() {
        val params = ParamSpec.parse(
            JSONArray("""[{"key":"m","label":"Model","type":"path","group":"model","group_read_only":true,"level":"basic"}]"""),
        )
        val cfg = ConfigState.of(JSONObject("""{"values":{"m":"/sdcard/models/Next.gguf"}}"""))
        val shown = PlanResult.of(JSONObject("""{"available":true,"model":"/data/models/Qwen3-30B.gguf"}"""))
        val none = PlanResult.of(JSONObject("""{"available":true,"none":true,"model":"/data/models/Qwen3-30B.gguf"}"""))
        // The plan's own model while it is shown; else what a load would open; else the loaded one.
        assertEquals("Qwen3-30B.gguf", planModelName(shown, params, cfg, "/x/Loaded.gguf"))
        assertEquals("Next.gguf", planModelName(none, params, cfg, "/x/Loaded.gguf"))
        assertEquals("Loaded.gguf", planModelName(null, params, ConfigState.of(JSONObject("""{"values":{"m":""}}""")), "/x/Loaded.gguf"))
        assertEquals("", planModelName(null, params, null, null))
    }

    @Test
    fun applyListsWhatChangedInTableOrderWordedFromTheTable() {
        val before = mapOf<String, Any?>("cache" to "auto", "mode" to "anon", "lanes" to 4L, "ctx" to 4096L)
        val after = mapOf<String, Any?>("cache" to 2048L, "mode" to "mmap", "lanes" to 0L, "ctx" to 4096.0, "later" to 1L)
        val changes = appliedChanges(before, after, table)
        assertEquals(listOf("cache", "mode", "lanes", "later"), changes.map { it.key })
        assertEquals("2048 MiB", changes[0].to)
        assertEquals("auto", changes[0].from)
        assertEquals("held in memory", changes[1].from)
        assertEquals("read from the file", changes[1].to)
        assertEquals("off", changes[2].to)
        // A key the table does not have is still listed, under its own name.
        assertEquals("later", changes[3].label)
        // Unset says so, and a switch reads on or off, as on the web.
        assertEquals("not set", changes[3].from)
        val flag = appliedChanges(mapOf("flag" to false), mapOf("flag" to true), table).single()
        assertEquals("off", flag.from)
        assertEquals("on", flag.to)
    }

    @Test
    fun theDiagnosticIsTheCommandAndTheWholeAccount() {
        assertEquals("bmoe-cli --a 1\n\nline\n", diagnosticText(listOf("--a", "1"), " line \n"))
        assertTrue(diagnosticText(emptyList(), "").startsWith("(no arguments"))
    }

    @Test
    fun theContextWarningIsTheServersAdviceLabelledFromTheTable() {
        val m = ModelInfo.of(JSONObject("""{"name":"m","path":"/m/m.gguf","n_ctx":4096,"ctx_advice":{"recommended":16384,"short":true,"param":"ctx","warn":true}}"""))
        val w = contextWarning(m, table)!!
        assertEquals(4096, w.nCtx)
        assertEquals(16384, w.recommended)
        assertTrue(w.short)
        assertTrue(w.warn)
        assertEquals("/m/m.gguf\n4096", w.dismissKey)
        // Short on a server only this phone reaches (or one that does not say) is no warning.
        val local = ModelInfo.of(JSONObject("""{"name":"m","n_ctx":4096,"ctx_advice":{"recommended":16384,"short":true,"param":"ctx"}}"""))
        assertFalse(contextWarning(local, table)!!.warn)
        // A refusal is another warning: it comes back after a dismissal and says what happened.
        val refused = ModelInfo.of(JSONObject("""{"name":"m","path":"/m/m.gguf","n_ctx":4096,"ctx_advice":{"recommended":16384,"short":true,"param":"ctx","warn":true,"refused":true}}"""))
        val r = contextWarning(refused, table)!!
        assertTrue(r.refused)
        assertTrue(r.dismissKey != w.dismissKey)
        assertTrue(r.text().startsWith("A request was refused"))
        assertTrue(w.text().contains("16384") && w.text().contains("4096"))
        assertEquals("Context", w.label)
        assertEquals("ctx", w.key)
        // A parameter the table does not have is named by its key; no advice is no warning.
        assertEquals("ctx", contextWarning(m, emptyList())!!.label)
        assertNull(contextWarning(ModelInfo.of(JSONObject("""{"name":"m","n_ctx":4096}""")), table))
        assertNull(contextWarning(null, table))
    }

    @Test
    fun theComparisonIsTheServersWordsAndTheExpectedRateNeverReadsZero() {
        // The server words measured against expected (`speed_check`), a ratio once far apart; the
        // app shows it as sent and never works it out from the two numbers.
        val far = planFigures(
            PlanResult.of(JSONObject("""{"available":true,"predicted":{"s_per_token":49.5},"measured":{"s_per_token":0.588,"cache_hit_pct":-1},
                "speed_check":{"badge":"84x","against":"the 0.020 expected","tone":"ok"}}""")),
        )
        assertEquals(SpeedCheck("84x", "the 0.020 expected", true), far.speedCheck)
        val slow = PlanResult.of(JSONObject("""{"available":true,"speed_check":{"badge":"0.31x","against":"the 4.0 expected","tone":"warn"}}"""))
        assertEquals(SpeedCheck("0.31x", "the 4.0 expected", false), slow.speedCheck)
        // Without the server's words there is no comparison, whatever the numbers say.
        assertNull(planFigures(PlanResult.of(JSONObject("""{"available":true,"predicted":{"s_per_token":49.5},"measured":{"s_per_token":0.588}}"""))).speedCheck)
        assertEquals("1.7", rateText(1.7))
        assertEquals("0.020", rateText(0.0202))
        assertEquals("0.0049", rateText(0.0049))
        assertEquals("-", rateText(0.0))
    }

    @Test
    fun aStoppedMeasurementIsReadAsCancelledNotAsAPlan() {
        val stopped = PlanResult.of(
            JSONObject("""{"available":true,"cancelled":true,"declined":true,"decline_reason":"the measurement was stopped"}"""),
        )
        assertTrue(stopped.available && stopped.cancelled)
        assertFalse(PlanResult.of(JSONObject("""{"available":true,"decisions":[]}""")).cancelled)
    }
}
