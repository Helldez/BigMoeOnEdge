package io.bigmoeonedge.app

import io.bigmoeonedge.app.engine.ConfigState
import io.bigmoeonedge.app.engine.ParamSpec
import io.bigmoeonedge.app.engine.advancedCards
import io.bigmoeonedge.app.engine.defaultText
import io.bigmoeonedge.app.engine.loadTarget
import io.bigmoeonedge.app.engine.resettableKeys
import io.bigmoeonedge.app.engine.sameValue
import io.bigmoeonedge.app.engine.settingsCards
import io.bigmoeonedge.app.engine.valueText
import io.bigmoeonedge.app.engine.yoursIn
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The settings form as one card per group, worked out from the parameter table alone. */
class SettingsFormTest {
    private val table = ParamSpec.parse(
        JSONArray(
            """[
              {"key":"model","label":"Model","type":"path","group":"model","group_label":"Model","group_order":0,
               "group_read_only":true,"level":"basic","help":"The gguf."},
              {"key":"io","label":"Read lanes","type":"int","group":"stream","group_label":"Streaming","group_order":2,
               "group_help":"How experts are read.","level":"advanced","form":true,"help":"Parallel reads.","flag":"--io","default":4},
              {"key":"cache","label":"Expert cache","type":"int","group":"cache","group_label":"Cache","group_order":1,
               "level":"basic","help":"How big the cache is.","default":"auto"},
              {"key":"warm","label":"Warm start","type":"bool","group":"cache","group_label":"Cache","group_order":1,
               "level":"basic","form":false,"help":"Reads the cache in ahead.","default":false},
              {"key":"dbg","label":"Trace","type":"bool","group":"cache","group_label":"Cache","group_order":1,
               "level":"debug","help":"Logs every read.","flag":"--trace","default":false},
              {"key":"exp","label":"Drop cold","type":"float","group":"cache","group_label":"Cache","group_order":1,
               "level":"experimental","help":"Skips experts.","default":0}
            ]""",
        ),
    )

    @Test
    fun cardsFollowTheGroupOrderAndListTheFormRowsInTableOrder() {
        val cards = settingsCards(table)
        assertEquals(listOf("model", "cache", "stream"), cards.map { it.group })
        assertTrue(cards[0].readOnly)
        // "form" decides, whatever the level; without it, a basic row is a form row.
        assertEquals(listOf("cache"), cards[1].params.map { it.key })
        assertEquals(listOf("io"), cards[2].params.map { it.key })
        assertEquals("How experts are read.", cards[2].help)
    }

    @Test
    fun advancedSettingsHoldEveryOtherRowInTheSameGroups() {
        val adv = advancedCards(table)
        assertEquals(listOf("cache"), adv.map { it.group })
        assertEquals(listOf("warm", "dbg", "exp"), adv[0].params.map { it.key })
        // With the form's cards, every settable row appears exactly once.
        val all = (settingsCards(table) + adv).flatMap { c -> c.params.map { it.key } }.sorted()
        assertEquals(table.map { it.key }.sorted(), all)
    }

    @Test
    fun resetAllLeavesTheLaunchFlagsAndTheReadOnlyGroup() {
        assertEquals(listOf("cache"), resettableKeys(listOf("model", "io", "cache"), setOf("io"), table))
    }

    @Test
    fun valuesCompareAcrossJsonTypes() {
        assertTrue(sameValue(8, "8"))
        assertTrue(sameValue(8L, 8.0))
        assertFalse(sameValue("auto", 4096))
    }

    @Test
    fun whatAHelpDialogSaysOfTheCommandLine() {
        val lanes = ParamSpec.of(JSONObject("""{"key":"lanes","type":"int","flag":"--lanes","min":1,"max":16,"default":4}"""))
        assertEquals("default 4, accepted from 1 to 16", defaultText(lanes))
        // A switch has no flag that takes a value: its switches name it.
        val mtp = ParamSpec.of(JSONObject("""{"key":"mtp","type":"bool","switches":[{"flag":"--mtp","value":"true"},{"flag":"--no-mtp","value":"false"}]}"""))
        assertEquals("--mtp --no-mtp", mtp.flag)
    }

    @Test
    fun whatThePersonSetIsListedInTableOrder() {
        val cfg = ConfigState.of(JSONObject("""{"values":{},"user_keys":["dbg","model","cache"],"launch_keys":["model"],"reload_keys":["dbg"],"flags":{"cache":"--cache 4"},"unmet":{"dbg":"No room."}}"""))
        assertEquals("--cache 4", cfg.flags["cache"])
        assertEquals(mapOf("dbg" to "No room."), cfg.unmet)
        assertEquals(setOf("model"), cfg.launchKeys)
        assertEquals(listOf("dbg"), cfg.reloadKeys)
        // The model is chosen on Models, not counted here.
        assertEquals(listOf("cache", "dbg"), yoursIn(table, cfg.userKeys).map { it.key })
    }

    @Test
    fun whatALoadOpensIsTheReadOnlyGroupsValue() {
        val chosen = ConfigState.of(JSONObject("""{"values":{"model":"/m.gguf","io":4}}"""))
        val none = ConfigState.of(JSONObject("""{"values":{"model":"","io":4}}"""))
        assertEquals("/m.gguf", loadTarget(table, chosen))
        assertEquals("", loadTarget(table, none))
        assertEquals("", loadTarget(null, chosen))
        assertEquals("", loadTarget(table, null))
    }

    @Test
    fun aFileThatGoesWithTheModelIsReadByItsName() {
        val draft = ParamSpec.parse(
            JSONArray("""[{"key":"draft","label":"Draft model","type":"text","group":"g","file":true,"choices":[{"value":"/m/a.gguf","label":"a.gguf"}]}]"""),
        ).first()
        assertTrue(draft.file)
        assertEquals("a.gguf", valueText(draft, "/m/a.gguf"))
        assertEquals("b.gguf", valueText(draft, "/elsewhere/b.gguf"))
    }
}
