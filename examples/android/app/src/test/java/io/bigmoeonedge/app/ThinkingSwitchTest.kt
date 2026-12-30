package io.bigmoeonedge.app

import io.bigmoeonedge.app.engine.ConfigState
import io.bigmoeonedge.app.engine.ModelInfo
import io.bigmoeonedge.app.engine.ThinkingSwitch
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/** When the composer offers Thinking, and where the switch starts. */
class ThinkingSwitchTest {
    private fun model(ctl: String) = ModelInfo.of(JSONObject("""{"name":"m.gguf","think_ctl":"$ctl"}"""))
    private fun config(json: String) = ConfigState.of(JSONObject(json))

    @Test
    fun aModelWithASwitchFollowsTheSetting() {
        val off = config("""{"values":{"think":false},"agent_think":true}""")
        assertEquals(ThinkingSwitch(default = false, alwaysThinks = false), ThinkingSwitch.of(model("template"), off))
        assertEquals(ThinkingSwitch(default = true, alwaysThinks = false), ThinkingSwitch.of(model("prefill"), null))
    }

    @Test
    fun aModelThatAlwaysThinksHasTheSwitchToo() {
        val off = config("""{"values":{"think":false},"agent_think":false}""")
        val on = config("""{"values":{"think":false},"agent_think":true}""")
        assertEquals(ThinkingSwitch(default = false, alwaysThinks = true), ThinkingSwitch.of(model("none"), off))
        assertEquals(ThinkingSwitch(default = true, alwaysThinks = true), ThinkingSwitch.of(model("none"), on))
    }

    @Test
    fun nothingToSwitchMeansNoSwitch() {
        assertNull(ThinkingSwitch.of(null, config("""{"agent_think":true}""")))
        // A server that does not say it can cut the reasoning short.
        assertNull(ThinkingSwitch.of(model("none"), config("""{"values":{"think":true}}""")))
        assertNull(ThinkingSwitch.of(model("none"), null))
    }
}
