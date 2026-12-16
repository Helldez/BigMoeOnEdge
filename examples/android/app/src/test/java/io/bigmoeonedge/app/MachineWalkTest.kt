package io.bigmoeonedge.app

import io.bigmoeonedge.app.engine.ParamSpec
import io.bigmoeonedge.app.engine.PlanDecision
import io.bigmoeonedge.app.engine.advancedCards
import io.bigmoeonedge.app.engine.groupOfKey
import io.bigmoeonedge.app.engine.machineGroups
import io.bigmoeonedge.app.engine.outsideWalk
import io.bigmoeonedge.app.engine.settingsCards
import org.json.JSONArray
import org.junit.Assert.assertEquals
import org.junit.Test

/** The Machine screen's walk, and Settings holding its rows too under Advanced settings: the web UI's rules. */
class MachineWalkTest {
    private val table = ParamSpec.parse(
        JSONArray(
            """[
              {"key":"think","label":"Thinking","type":"bool","group":"generation","group_label":"Generation","group_order":1,
               "group_place":"answer","level":"basic","form":true},
              {"key":"cache","label":"Cache","type":"int","group":"cache","group_label":"CACHE","group_order":6,
               "group_place":"machine","group_part":"memory","level":"advanced","form":true},
              {"key":"threads","label":"Threads","type":"int","group":"devices","group_label":"DEVICES","group_order":2,
               "group_place":"machine","group_part":"compute","level":"basic","form":true},
              {"key":"devices","label":"Devices","type":"choice","group":"devices","group_label":"DEVICES","group_order":2,
               "group_place":"machine","group_part":"compute","level":"advanced","form":false},
              {"key":"lanes","label":"Lanes","type":"int","group":"devices","group_label":"DEVICES","group_order":2,
               "group_place":"machine","group_part":"compute","level":"experimental","form":false},
              {"key":"deep","label":"Deep","type":"int","group":"devices","group_label":"DEVICES","group_order":2,
               "group_place":"machine","group_part":"compute","level":"debug","form":false},
              {"key":"model","label":"Model","type":"path","group":"model","group_label":"Model","group_order":0,
               "group_read_only":true,"level":"basic"}
            ]""",
        ),
    )

    private fun dec(knob: String) = PlanDecision(knob = knob, value = "1", source = "derived", reason = "", group = "set")

    @Test
    fun walksTheMachineGroupsInOrder() {
        val g = machineGroups(listOf(dec("devices"), dec("think")), null, table, setOf("lanes"))
        assertEquals(listOf("devices", "cache"), g.map { it.group })
        assertEquals("compute", g[0].part)
        // Table order, and who set a row does not move it.
        assertEquals(listOf("threads", "devices"), g[0].rows.map { it.key })
        assertEquals(listOf("lanes", "deep"), g[0].more.map { it.key })
        assertEquals(listOf("think"), outsideWalk(listOf(dec("devices"), dec("think")), table).map { it.key })
        assertEquals(1, g[0].yours)
        assertEquals(listOf("cache"), g[1].rows.map { it.key })
        assertEquals(1, groupOfKey(g, "cache"))
        assertEquals(0, groupOfKey(g, "devices"))
        assertEquals(-1, groupOfKey(g, "think"))
    }

    @Test
    fun showsEveryRowThePlanSettled() {
        val g = machineGroups(emptyList(), listOf("lanes"), table, emptySet())
        assertEquals(listOf("threads", "lanes"), g[0].rows.map { it.key })
        assertEquals(listOf("devices", "deep"), g[0].more.map { it.key })
    }

    @Test
    fun settingsHoldsEveryRowOnce() {
        val shown = (settingsCards(table) + advancedCards(table)).flatMap { c -> c.params.map { it.key } }
        assertEquals(listOf("model", "think", "threads", "devices", "lanes", "deep", "cache"), shown)
    }

    @Test
    fun anOlderServerKeepsEveryRowInSettings() {
        val old = ParamSpec.parse(JSONArray("""[{"key":"t","label":"T","type":"int","group":"g","group_label":"G","level":"basic"}]"""))
        assertEquals("answer", old.first().groupPlace)
        assertEquals(listOf("t"), settingsCards(old).flatMap { c -> c.params.map { it.key } })
    }
}
