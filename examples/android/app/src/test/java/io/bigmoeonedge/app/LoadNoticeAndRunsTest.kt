package io.bigmoeonedge.app

import io.bigmoeonedge.app.engine.RunEntry
import io.bigmoeonedge.app.engine.ServerInfo
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * What the server keeps of the last load and of the runs, as the app reads it: a load that did not
 * open the model is said in the server's words, and a run carries what loading it again takes.
 */
class LoadNoticeAndRunsTest {
    private fun info(lastLoad: JSONObject?) =
        ServerInfo.of(JSONObject().put("version", "x").put("state", "empty").put("generating", false).put("last_load", lastLoad ?: JSONObject.NULL))

    @Test
    fun aFailedLoadIsSaidWithWhy() {
        val l = info(JSONObject().put("model", "Example-MoE-35B-A3B-Q4_K_M.gguf").put("outcome", "failed").put("message", "out of memory")).lastLoad!!
        assertFalse(l.endedEngine)
        assertEquals("Example MoE 35B A3B did not load: out of memory", l.text())
    }

    @Test
    fun aLoadTheEngineEndedIsSaid() {
        val l = info(JSONObject().put("model", "m.gguf").put("outcome", "ended_engine").put("message", "")).lastLoad!!
        assertTrue(l.endedEngine && l.text().contains("The engine stopped while"))
    }

    @Test
    fun noNoticeFromANullOrAnOlderServer() {
        assertNull(info(null).lastLoad)
        assertNull(ServerInfo.of(JSONObject().put("state", "empty")).lastLoad)
    }

    @Test
    fun aRunCarriesWhatLoadingItAgainTakes() {
        val runs = RunEntry.list(
            JSONObject().put(
                "runs",
                JSONArray()
                    .put(JSONObject().put("id", "7").put("model", "a.gguf").put("current", true).put("loadable", true))
                    .put(JSONObject().put("id", "6").put("model", "b.gguf").put("loadable", false))
                    .put(JSONObject().put("model", "old.gguf")),
            ),
        )
        assertEquals(listOf("7", "6", ""), runs.map { it.id })
        assertTrue(runs[0].current && runs[0].loadable)
        assertFalse(runs[1].current || runs[1].loadable)
        assertFalse(runs[2].loadable)
    }
}
