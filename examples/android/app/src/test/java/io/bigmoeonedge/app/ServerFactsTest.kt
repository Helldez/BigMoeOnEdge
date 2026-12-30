package io.bigmoeonedge.app

import io.bigmoeonedge.app.data.ConfigGlossary
import io.bigmoeonedge.app.data.Csv
import io.bigmoeonedge.app.data.Telemetry
import io.bigmoeonedge.app.data.applyDone
import io.bigmoeonedge.app.data.applyToken
import io.bigmoeonedge.app.data.breakdown
import io.bigmoeonedge.app.data.runTitle
import io.bigmoeonedge.app.data.summaryFields
import io.bigmoeonedge.app.engine.ModelInfo
import io.bigmoeonedge.app.engine.ModelsList
import io.bigmoeonedge.app.engine.ParamSpec
import io.bigmoeonedge.app.engine.shortValue
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.file.Files

/**
 * What the app reads from the server instead of deciding for itself: the flash term and the
 * threads behind the live card, every file of a model, the labels of a run's settings, and a
 * summary's fields by name.
 */
class ServerFactsTest {
    @Test
    fun theModelOverAnAnswerIsItsFileNameWithoutExtensionOrShard() {
        fun label(name: String) = ModelInfo.of(JSONObject().put("name", name))!!.label
        assertEquals("Qwen3-30B-A3B-Q4_K_M", label("Qwen3-30B-A3B-Q4_K_M.gguf"))
        assertEquals("DeepSeek-V4.1-Q2_K", label("DeepSeek-V4.1-Q2_K-00001-of-00004.gguf"))
        assertEquals(".gguf", label(".gguf"))
    }

    @Test
    fun theFlashBarIsTheTermTheServerChoseAndComputeDividesByItsThreads() {
        val t = Telemetry().applyToken(
            JSONObject("""{"step":3,"steps":10,"wall_ms":100,"io_ms":400,"stall_ms":20,"flash_wait_ms":20,"mgmt_ms":5,"cpu_ms":240}"""),
        )
        t.computeThreads = 4
        t.busyThreads = 8
        val b = breakdown(t)
        // io_ms is summed lane time under overlap (400 > the 100 ms wall): never what the bar shows.
        assertEquals(20.0, b.flashWaitMs, 1e-9)
        assertEquals(60.0, b.computeMs, 1e-9)
        assertEquals(15.0, b.unattributedMs, 1e-9)
        assertEquals(30.0, b.cpuBusyPct, 1e-9)

        t.applyDone(JSONObject("""{"tokens":10,"tok_s":5,"flash_wait_s_tok":0.05,"mgmt_s_tok":0,"cpu_s_tok":0.4}"""))
        val avg = breakdown(t)
        assertTrue(avg.isAverage)
        assertEquals(50.0, avg.flashWaitMs, 1e-9)
        assertEquals(100.0, avg.computeMs, 1e-9)
    }

    @Test
    fun theCachesAccountPerToken() {
        val t = Telemetry().applyDone(JSONObject("""{"tokens":40,"tok_s":2.3,"cache_rereads":488,"flash_wait_s_tok":0.234}"""))
        assertEquals(12.2, t.cacheRereadsPerTok, 1e-9)
        assertEquals(234.0, t.avgFlashWaitMs, 1e-9)
        assertEquals(-1.0, Telemetry().applyDone(JSONObject("""{"tokens":40}""")).cacheRereadsPerTok, 1e-9)
    }

    @Test
    fun unknownThreadsLeaveTheComputeBarEmptyRatherThanGuessed() {
        val b = breakdown(Telemetry().applyToken(JSONObject("""{"step":1,"wall_ms":100,"flash_wait_ms":10,"cpu_ms":400}""")))
        assertEquals(0.0, b.computeMs, 1e-9)
        assertEquals(-1.0, b.cpuBusyPct, 1e-9)
    }

    @Test
    fun speculativeBatchesScaleRateAndCarryAlongRowsPreservePassMetrics() {
        val t = Telemetry()
        t.computeThreads = 4
        t.busyThreads = 4
        t.applyToken(JSONObject("""{"step":1,"steps":10,"wall_ms":90,"flash_wait_ms":18,"mgmt_ms":3,"cpu_ms":240,"cache_hit_pct":70,"mtp_batch":3}"""))
        assertEquals(3, t.mtpBatch)
        assertEquals(1000.0 * 3 / 90.0, t.tokensPerSecond, 1e-9)
        t.applyToken(JSONObject("""{"step":2,"steps":10,"wall_ms":0,"flash_wait_ms":0,"mgmt_ms":0,"cpu_ms":0,"cache_hit_pct":75,"mtp_batch":3}"""))
        assertEquals(2, t.step)
        assertEquals(75.0, t.cacheHitPct, 1e-9)
        assertEquals(90.0, t.wallMs, 1e-9)
        assertEquals(1000.0 * 3 / 90.0, t.tokensPerSecond, 1e-9)
        val b = breakdown(t)
        assertEquals(30.0, b.wallMs, 1e-9)
        assertEquals(6.0, b.flashWaitMs, 1e-9)
        assertEquals(1.0, b.mgmtMs, 1e-9)
        assertEquals(20.0, b.computeMs, 1e-9)
        assertEquals(3.0, b.unattributedMs, 1e-9)
    }

    @Test
    fun theLoadedModelCarriesItsThreads() {
        val m = ModelInfo.of(JSONObject("""{"name":"m","path":"/p","streaming":true,"compute_threads":6,"busy_threads":10}"""))!!
        assertEquals(6, m.computeThreads)
        assertEquals(10, m.busyThreads)
    }

    @Test
    fun aModelIsEveryFileTheServerListed() {
        val list = ModelsList.of(
            JSONObject(
                """{"models_dir":"/a","scan_dirs":["/b"],"catalog":[],"local":[
                  {"name":"m-00001-of-00002.gguf","path":"/b/m-00001-of-00002.gguf","dir":"/b","bytes":3,"shards":2,
                   "files":["/b/m-00001-of-00002.gguf","/b/m-00002-of-00002.gguf"],"arch":"qwen3moe","streamable":true,"complete":true},
                  {"name":"d.gguf","path":"/a/d.gguf","dir":"/a","bytes":1,"shards":1,"files":["/a/d.gguf"],"arch":"llama","streamable":false,"complete":true}]}""",
            ),
        )
        assertEquals(listOf("/b"), list.scanDirs)
        assertEquals(listOf("/b/m-00001-of-00002.gguf", "/b/m-00002-of-00002.gguf"), list.local[0].files)
        assertEquals("/b", list.local[0].dir)
        assertEquals(setOf("m-00001-of-00002.gguf", "m-00002-of-00002.gguf", "d.gguf"), list.fileNames)
    }

    private val table = ParamSpec.parse(
        JSONArray(
            """[
              {"key":"cache-mb","label":"Expert cache","type":"int","group":"c","group_label":"C","level":"basic","scope":"session","help":"how big","flag":"--cache-mb","unit":"MiB","default":"auto"},
              {"key":"overlap","label":"Overlap","type":"bool","group":"c","group_label":"C","level":"advanced","scope":"session","help":"","flag":"--overlap","default":true},
              {"key":"drop-cold-frac","label":"Drop cold experts","type":"float","group":"x","group_label":"X","level":"experimental","scope":"session","help":"","flag":"--drop","lossy":true,"default":0},
              {"key":"spec","label":"Speculation","type":"choice","group":"x","group_label":"X","level":"experimental","scope":"session","help":"","flag":"--spec","lossy":true,"default":"off"}
            ]""",
        ),
    )

    @Test
    fun aRunsSettingsAreLabelledAndOrderedByTheParameterTable() {
        val g = ConfigGlossary(table)
        val info = linkedMapOf(
            "engine" to "0.30.0", "model" to "q.gguf", "streaming" to "1",
            "spec" to "off", "overlap" to "1", "cache_mb" to "2048", "drop_cold_frac" to "0.25", "newer_knob" to "7",
        )
        val rows = g.rows(info)
        assertEquals(listOf("engine", "model", "streaming", "cache_mb", "overlap", "drop_cold_frac", "spec", "newer_knob"), rows.map { it.first })
        assertEquals(Triple("overlap", "Overlap", "on"), rows[4])
        assertEquals(Triple("cache_mb", "Expert cache", "2048 MiB"), rows[3])
        // A key the table does not know is still shown, under its own name.
        assertEquals(Triple("newer_knob", "newer_knob", "7"), rows.last())
        // The identity names what changes the reply and is off its default, and nothing else.
        assertEquals("q.gguf, streamed, Drop cold experts 0.25", Csv(emptyList(), emptyList(), emptyList(), info).label(g))
        // A file recorded before the app wrote its own preamble names the same fact moe_stream.
        val older = linkedMapOf("model" to "q.gguf", "moe_stream" to "0")
        assertEquals("q.gguf, mmap baseline", Csv(emptyList(), emptyList(), emptyList(), older).label(g))
    }

    @Test
    fun aSummaryIsReadByFieldName() {
        val f = summaryFields("# summary turn=2 tokens=40 tok/s=3.250 cache_hit_pct=81.0 cancelled=1")
        assertEquals("3.250", f["tok/s"])
        assertEquals("2", f["turn"])
        assertEquals("1", f["cancelled"])

        val csv = Files.createTempFile("bmoe", ".csv").toFile()
        try {
            csv.writeText(
                "# bmoe_metrics v=app engine=1 model=Qwen3.gguf\nstep,wall_ms,turn\n1,10,1\n" +
                    "# summary turn=1 tokens=1 tok/s=1.45\n# summary turn=2 tok/s=0.75 tokens=1\n",
            )
            assertEquals("Q, 1.45→0.75 t/s", runTitle(csv))
        } finally {
            csv.delete()
        }
    }

    @Test
    fun aLongSettingValueIsCutShort() {
        assertEquals("x".repeat(120), shortValue("x".repeat(120)))
        assertEquals("x".repeat(119) + "…", shortValue("x".repeat(121)))
    }

    @Test
    fun runEntryParsesNonDefaultSettingsAndFallsBackToChanged() {
        val runs = io.bigmoeonedge.app.engine.RunEntry.list(
            JSONObject(
                """{"runs":[
                  {"id":"2","model":"a.gguf","started":10,"auto":true,"sentence":"Streams","tokens":64,"cache_hit_pct":81.5,
                   "changed":[{"key":"ctx-size","label":"Context","value_text":"8192"}],
                   "non_default":[{"key":"cache-mb","label":"Cache","value_text":"4.0 GiB","default_text":"0","source":"plan"}]},
                  {"id":"1","model":"b.gguf","started":5,"auto":false,
                   "changed":[{"key":"temp","label":"Temperature","value_text":"0.7"}]}
                ]}""",
            ),
        )
        assertEquals(2, runs.size)
        assertEquals("Streams", runs[0].sentence)
        assertEquals(64, runs[0].tokens)
        assertEquals(81.5, runs[0].cacheHitPct, 1e-9)
        assertEquals("cache-mb", runs[0].effectiveSettings.single().key)
        assertEquals("plan", runs[0].effectiveSettings.single().source)
        assertEquals("temp", runs[1].effectiveSettings.single().key)
        assertEquals("user", runs[1].effectiveSettings.single().source)
    }

    @Test
    fun draftingIsInTheSpeedAndNotInTheCpuOccupancy() {
        val t = Telemetry(computeThreads = 4, busyThreads = 4)
        t.applyToken(JSONObject("""{"step":1,"wall_ms":150,"mtp_draft_ms":60,"cpu_ms":360,"mtp_batch":3}"""))
        assertEquals(20.0, t.tokensPerSecond, 1e-9)
        assertEquals(100.0, breakdown(t).cpuBusyPct, 1e-9)
        t.applyDone(JSONObject("""{"tokens":3,"tok_s":20,"mtp_draft_s_tok":0.02,"cpu_s_tok":0.12}"""))
        assertEquals(100.0, breakdown(t).cpuBusyPct, 1e-9)
    }
}
