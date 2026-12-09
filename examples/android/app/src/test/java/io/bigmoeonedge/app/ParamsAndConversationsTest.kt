package io.bigmoeonedge.app

import io.bigmoeonedge.app.data.Conversation
import io.bigmoeonedge.app.data.ConversationStore
import io.bigmoeonedge.app.engine.ChatMessage
import io.bigmoeonedge.app.engine.ParamSpec
import io.bigmoeonedge.app.engine.PlanDecision
import io.bigmoeonedge.app.engine.automaticNow
import io.bigmoeonedge.app.engine.choiceOf
import io.bigmoeonedge.app.engine.withBackend
import io.bigmoeonedge.app.engine.multiSelected
import io.bigmoeonedge.app.engine.multiValue
import io.bigmoeonedge.app.engine.paramValueFromText
import io.bigmoeonedge.app.engine.paramValueText
import org.json.JSONArray
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.file.Files

/** The parameter table as the settings screen reads it, and the conversation files. */
class ParamsAndConversationsTest {
    private val table = JSONArray(
        """[
          {"key":"cache-mb","label":"Expert cache","type":"int","group":"cache","group_label":"Expert cache","level":"basic",
           "scope":"session","help":"h","flag":"--cache-mb","min":0,"max":2147483647,"unit":"MiB","accepts_auto":true,"default":"auto"},
          {"key":"overlap","label":"Overlap","type":"bool","group":"cache","group_label":"Expert cache","level":"advanced","scope":"session","help":"","flag":"--overlap","default":true},
          {"key":"dense-weights","label":"Dense","type":"choice","group":"dense","group_label":"Dense weights","level":"basic","scope":"session","help":"",
           "flag":"--dense-weights","choices":[{"value":"anon","label":"Anon"},{"value":"mmap","label":"Mmap"}],"default":"anon"}
        ]""",
    )

    @Test
    fun groupsKeepTheTablesOrder() {
        val specs = ParamSpec.parse(table)
        val groups = ParamSpec.grouped(specs)
        assertEquals(listOf("Expert cache", "Dense weights"), groups.map { it.first })
        assertEquals(listOf("cache-mb", "overlap"), groups[0].second.map { it.key })
        assertEquals(listOf("anon" to "Anon", "mmap" to "Mmap"), specs[2].choices)
        assertEquals("MiB", specs[0].unit)
        // A table without "form" offers its basic rows to a form.
        assertEquals(listOf(true, false, true), specs.map { it.form })
        assertTrue(specs[0].acceptsAuto)
    }

    @Test
    fun groupsFollowTheTablesGroupOrderWhenItIsSent() {
        val specs = ParamSpec.parse(
            JSONArray(
                """[
                  {"key":"a","group":"late","group_label":"Late","group_order":2},
                  {"key":"b","group":"early","group_label":"Early","group_order":0},
                  {"key":"c","group":"late","group_label":"Late","group_order":2},
                  {"key":"d","group":"unordered","group_label":"Unordered"}
                ]""",
            ),
        )
        val groups = ParamSpec.grouped(specs)
        assertEquals(listOf("Early", "Late", "Unordered"), groups.map { it.first })
        assertEquals(listOf("a", "c"), groups[1].second.map { it.key })
    }

    @Test
    fun aDeviceRowOffersAutomaticAndNamesWhatItComesTo() {
        val row = ParamSpec.of(
            org.json.JSONObject(
                """{"key":"prefill-device","label":"Reading your message","type":"choice","group":"devices",
                    "group_label":"Where it runs","level":"advanced","scope":"session","help":"h","flag":"--prefill-device",
                    "choices":[{"value":"cpu","label":"Processor"},{"value":"NPU0","label":"The NPU"}],
                    "automatic":true,"automatic_label":"Automatic","default":""}""",
            ),
        )
        assertTrue(row.automatic)
        assertEquals("Automatic", row.automaticLabel)
        assertEquals("The NPU", automaticNow(row, "NPU0", null))
        val planned = PlanDecision(knob = "prefill-device", value = "NPU0", source = "measured", reason = "")
        assertEquals("The NPU", automaticNow(row, "", planned))
        assertEquals("", automaticNow(row, "", null))
        // A table without the field offers no Automatic.
        assertTrue(ParamSpec.parse(table).none { it.automatic })
    }

    @Test
    fun cardsTickedTogetherReadAndStoreAsTheirNames() {
        val row = ParamSpec.of(
            org.json.JSONObject(
                """{"key":"devices","label":"Writing the answer","type":"choice","group":"devices",
                    "group_label":"Where it runs","level":"advanced","scope":"session","help":"h","flag":"--devices",
                    "choices":[{"value":"GPU0","label":"Card (1)"},{"value":"GPU1","label":"Card (2)"}],
                    "automatic":true,"automatic_label":"Automatic","multiple":true,
                    "empty_value":"cpu","empty_label":"Processor only","default":"auto"}""",
            ),
        )
        assertTrue(row.multiple)
        assertEquals(listOf("GPU0", "GPU1"), multiSelected(row, "all"))
        assertEquals(listOf("GPU1"), multiSelected(row, "GPU1"))
        assertEquals(emptyList<String>(), multiSelected(row, "cpu"))
        assertEquals("GPU0,GPU1", multiValue(row, listOf("GPU1", "GPU0")))
        assertEquals("cpu", multiValue(row, emptyList()))
        assertEquals("Card (1), Card (2)", automaticNow(row, "GPU0,GPU1", null))
        assertEquals("Processor only", automaticNow(row, "cpu", null))
    }

    @Test
    fun aCardTwoBackendsDriveIsOneChoiceAndThePlanSaysWhoRunsIt() {
        val row = ParamSpec.of(
            org.json.JSONObject(
                """{"key":"devices","label":"Writing the answer","type":"choice","group":"devices",
                    "group_label":"Where it runs","level":"advanced","scope":"session","help":"h","flag":"--devices",
                    "choices":[{"value":"A0","label":"Card (1)","backends":[{"value":"A0","label":"One"},{"value":"B0","label":"Two"}]},
                               {"value":"A1","label":"Card (2)","verdict":{"badge":"Wrong results","why":"It did not match."}}],
                    "automatic":true,"multiple":true,"empty_value":"cpu","empty_label":"Processor only","default":"auto"}""",
            ),
        )
        assertEquals(listOf("A0" to "One", "B0" to "Two"), row.choiceBackends["A0"])
        assertEquals("Wrong results" to "It did not match.", row.choiceVerdicts["A1"])
        assertEquals("A0", choiceOf(row, "B0"))
        assertEquals(listOf("B0", "A1"), multiSelected(row, "B0,A1"))
        assertEquals("B0,A1", multiValue(row, withBackend(row, listOf("A0", "A1"), "A0", "B0")))
        assertEquals("Card (1)", automaticNow(row, "B0", null))
        val planned = PlanDecision(knob = "devices", value = "auto", source = "derived", reason = "", nowText = "Card (1), Card (2)")
        assertEquals("Card (1), Card (2)", automaticNow(row, "cpu", planned))
    }

    @Test
    fun specialValuesTypicalRangeAndAdvancedRows() {
        val row = ParamSpec.of(
            org.json.JSONObject(
                """{"key":"io-threads","label":"Read lanes","type":"int","group":"streaming","group_label":"Streaming",
                    "level":"advanced","scope":"session","help":"Parallel expert-read lanes, including the calling thread. 1 is the serial baseline.",
                    "flag":"--io-threads","min":1,"max":16,"unit":"lanes","typical":{"min":2,"max":8},
                    "special":[{"value":0,"label":"off"}],"default":4}""",
            ),
        )
        assertEquals(2.0..8.0, row.typical)
        assertEquals("usually 2 to 8", row.typicalText())
        assertEquals("off", row.specialLabel(0L))
        assertEquals("off", row.specialLabel(0.0))
        assertNull(row.specialLabel(4L))
        assertEquals("Parallel expert-read lanes, including the calling thread." to "1 is the serial baseline.", row.helpParts())
        val specs = ParamSpec.parse(table)
        assertNull(specs[0].typicalText())
    }

    @Test
    fun lanAddressIsIpv4AndReachable() {
        val a = listOf("127.0.0.1", "169.254.3.4", "192.168.1.23", "fe80::1", "192.168.1.23", "10.0.0.5")
            .map { java.net.InetAddress.getByName(it) }
        assertEquals(listOf("192.168.1.23", "10.0.0.5"), io.bigmoeonedge.app.engine.LanAddress.pick(a))
        // The port the server took, whichever it is: never one the app assumed.
        assertEquals("http://192.168.1.23:8771/v1", io.bigmoeonedge.app.engine.LanAddress.url("192.168.1.23", 8771))
        assertEquals("http://192.168.1.23:8771", io.bigmoeonedge.app.engine.LanAddress.address("192.168.1.23", 8771))
    }

    @Test
    fun fieldTextBecomesTheWireValueOfTheRowsType() {
        val specs = ParamSpec.parse(table)
        assertEquals(2000L, paramValueFromText(specs[0], " 2000 "))
        assertEquals("auto", paramValueFromText(specs[0], "auto"))
        assertNull(paramValueFromText(specs[0], "lots"))
        assertEquals(true, paramValueFromText(specs[1], "true"))
        assertNull(paramValueFromText(specs[1], "yes"))
        assertEquals("mmap", paramValueFromText(specs[2], "mmap"))
        assertEquals("4", paramValueText(4.0))
        assertEquals("0.15", paramValueText(0.15))
        assertEquals("auto", paramValueText("auto"))
    }

    @Test
    fun conversationsSurviveARoundTripThroughTheirFiles() {
        val dir = Files.createTempDirectory("conv").toFile()
        val store = ConversationStore(dir)
        val c = Conversation.fresh().copy(
            title = Conversation.titleFor("What is a mixture of experts?\nsecond line"),
            messages = listOf(ChatMessage("user", "What is a mixture of experts?"), ChatMessage("assistant", "A model…", "think", "3 tok/s")),
            model = "m.gguf",
        )
        store.save(c)
        assertEquals(c, store.load(c.id))
        val list = store.list()
        assertEquals(1, list.size)
        assertEquals("What is a mixture of experts?", list[0].title)
        assertEquals(2, list[0].messageCount)
        store.delete(c.id)
        assertNull(store.load(c.id))
        assertEquals(0, store.list().size)
    }

    @Test
    fun titlesAreTheFirstLineCutToFit() {
        assertEquals("New chat", Conversation.titleFor("   \n  "))
        val long = "a".repeat(80)
        assertEquals(48, Conversation.titleFor(long).length)
        assertTrue(Conversation.titleFor(long).endsWith("…"))
    }
}
