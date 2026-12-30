package io.bigmoeonedge.app

import io.bigmoeonedge.app.chat.TurnFigures
import io.bigmoeonedge.app.data.Telemetry
import io.bigmoeonedge.app.data.applyToken
import io.bigmoeonedge.app.data.formatBytes
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * The cases every UI reads (ui/src/lib/parity.json), so a size and a split of a token's time read
 * the same on the phone as on the desktop: read from the repository, never copied here.
 */
class ParityTest {
    private val cases: JSONObject by lazy {
        var dir: File? = File(System.getProperty("user.dir")).absoluteFile
        while (dir != null && !File(dir, "ui/src/lib/parity.json").isFile) dir = dir.parentFile
        JSONObject(File(checkNotNull(dir) { "ui/src/lib/parity.json not found above the test's folder" }, "ui/src/lib/parity.json").readText())
    }

    @Test
    fun sizesAreWrittenAsTheWebWritesThem() {
        val bytes = cases.getJSONArray("bytes")
        assertTrue(bytes.length() > 0)
        for (i in 0 until bytes.length()) {
            val c = bytes.getJSONArray(i)
            assertEquals(c.getString(1), formatBytes(c.getLong(0)))
        }
    }

    @Test
    fun aSplitAddsToAHundredWithTiesToTheEarlierPart() {
        val split = cases.getJSONArray("split")
        assertTrue(split.length() > 0)
        for (i in 0 until split.length()) {
            val c = split.getJSONObject(i)
            val parts = c.getJSONArray("parts").let { a -> (0 until a.length()).map { a.getDouble(it) } }
            val pct = c.getJSONArray("pct").let { a -> (0 until a.length()).map { a.getInt(it) } }
            assertEquals("parts $parts", pct, TurnFigures.largestRemainder(parts))
        }
    }

    @Test
    fun tokenRateMatchesSharedParityCases() {
        val rates = cases.getJSONArray("token_rate")
        assertTrue(rates.length() > 0)
        for (i in 0 until rates.length()) {
            val c = rates.getJSONObject(i)
            val t = Telemetry().applyToken(c)
            assertEquals("case $c", c.getDouble("tok_s"), t.tokensPerSecond, 1e-6)
        }
    }
}
